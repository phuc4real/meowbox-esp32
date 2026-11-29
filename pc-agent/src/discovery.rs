//! Reach the MeowBox speaker at the IP the user typed (docs/firmware_v0.2.0.md, 2.2).
//!
//! No discovery of our own on the LAN (no mDNS queries, no UDP broadcast): those get flagged or filtered on managed
//! networks and PCs. The user types the IP shown on the speaker's System screen; `find_speaker` checks the typed IP
//! and the last working one with GET /api/ping, and when neither answers (the router gave the speaker a new IP) asks
//! Windows for the speaker's name, meowbox-xxxx.local, as any program would.

use crate::config::Config;
use serde_json::Value;
use std::net::IpAddr;
use std::time::Duration;

#[derive(Debug, Clone, PartialEq)]
pub struct Speaker {
    pub name: String,
    /// "ip" or "ip:port".
    pub host: String,
    pub ver: String,
    pub proto: i64,
    /// ping | last | manual
    pub how: String,
}

impl Speaker {
    pub fn ip(&self) -> &str {
        self.host.split(':').next().unwrap_or("")
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PingError {
    BadAddress,
    /// Something answers HTTP there, but it is not a MeowBox (or an old firmware).
    NotMeowbox,
    NoAnswer,
}

impl PingError {
    pub fn key(self) -> &'static str {
        match self {
            Self::BadAddress => "bad_address",
            Self::NotMeowbox => "not_meowbox",
            Self::NoAnswer => "no_answer",
        }
    }
}

/// HTTP client for the speaker: LAN only, so never through a proxy. Built once (a clone shares it). No idle
/// connections are kept: a pooled connection belongs to the tokio runtime that opened it, and the CLI and tests run
/// more than one runtime in a process; requests to the speaker are rare anyway (the stream is the WebSocket).
pub fn lan_client() -> reqwest::Client {
    static C: std::sync::LazyLock<reqwest::Client> = std::sync::LazyLock::new(|| {
        reqwest::Client::builder().no_proxy().pool_max_idle_per_host(0).build().expect("http client")
    });
    C.clone()
}

/// GET http://host/api/ping: is it a MeowBox, and which one?
pub async fn ping_detail_with(host: &str, timeout: Duration) -> Result<Speaker, PingError> {
    let ip = host.split(':').next().unwrap_or("");
    if ip.parse::<IpAddr>().is_err() {
        return Err(PingError::BadAddress);
    }
    let r = lan_client()
        .get(format!("http://{host}/api/ping"))
        .timeout(timeout)
        .send()
        .await
        .map_err(|_| PingError::NoAnswer)?;
    if !r.status().is_success() {
        return Err(PingError::NotMeowbox);
    }
    let body = r.bytes().await.map_err(|_| PingError::NoAnswer)?;
    let j: Value = serde_json::from_slice(&body).map_err(|_| PingError::NotMeowbox)?;
    let name = j.get("name").and_then(Value::as_str).unwrap_or("");
    if !name.starts_with("MeowBox") {
        return Err(PingError::NotMeowbox);
    }
    let proto = match j.get("proto") {
        Some(Value::Number(n)) => n.as_i64().unwrap_or(0),
        Some(Value::String(s)) => s.trim().parse().unwrap_or(0),
        _ => 0,
    };
    Ok(Speaker {
        name: name.to_owned(),
        host: host.to_owned(),
        ver: j.get("ver").and_then(Value::as_str).unwrap_or("").to_owned(),
        proto,
        how: "ping".into(),
    })
}

/// Like `ping` but says why it failed.
pub async fn ping_detail(host: &str) -> Result<Speaker, PingError> {
    ping_detail_with(host, Duration::from_millis(2500)).await
}

pub async fn ping(host: &str) -> Option<Speaker> {
    ping_detail_with(host, Duration::from_secs(2)).await.ok()
}

/// How long the typed IP still gets once the last working IP has answered: both are on the LAN, so a live typed IP
/// answers about as fast, and a dead one no longer costs its whole ping timeout.
const TYPED_GRACE: Duration = Duration::from_millis(500);

/// The speaker at the typed IP, else at the last working one, if it answers (and has the name in `speaker`, if
/// set). Both are pinged at once; the typed IP wins when both answer, so a new one wins over a stale last_host.
/// `report(step)` says which IPs are tried.
pub async fn find_speaker(cfg: &Config, report: impl Fn(&str)) -> Option<Speaker> {
    find_speaker_with(cfg, report, Duration::from_secs(2)).await
}

async fn find_speaker_with(cfg: &Config, report: impl Fn(&str), timeout: Duration) -> Option<Speaker> {
    let want = cfg.speaker.as_str();
    let (typed, last) = (cfg.host.as_str(), cfg.last_host.as_str());
    let last = if last == typed { "" } else { last };
    let check = |h: &str, how: &'static str| {
        let h = h.to_owned();
        async move {
            if h.is_empty() {
                return None;
            }
            let mut sp = ping_detail_with(&h, timeout).await.ok()?;
            if !want.is_empty() && sp.name != want {
                return None;
            }
            sp.how = how.into();
            Some(sp)
        }
    };
    match (typed.is_empty(), last.is_empty()) {
        (true, true) => return None,
        (false, true) => report(&format!("ip {typed}")),
        (true, false) => report(&format!("ip {last}")),
        (false, false) => report(&format!("ip {typed}, {last}")),
    }
    let typed_fut = check(typed, "manual");
    let last_fut = check(last, "last");
    tokio::pin!(typed_fut, last_fut);
    let found = tokio::select! {
        sp = &mut typed_fut => match sp {
            Some(sp) => Some(sp),
            None => last_fut.await,
        },
        sp = &mut last_fut => match sp {
            Some(sp) => tokio::time::timeout(TYPED_GRACE, typed_fut).await.ok().flatten().or(Some(sp)),
            None => typed_fut.await,
        },
    };
    if found.is_some() || want.is_empty() {
        return found;
    }
    // a new IP from the router: the speaker's name still resolves (Windows' own mDNS resolver)
    let name = format!("{}.local", want.to_lowercase());
    report(&format!("name {name}"));
    let ip = tokio::time::timeout(Duration::from_secs(3), tokio::net::lookup_host((name.as_str(), 80)))
        .await
        .ok()?
        .ok()?
        .find(|a| a.is_ipv4())?
        .ip()
        .to_string();
    check(&ip, "name").await
}

/// IPv4 networks of this PC's interfaces (no loopback / link-local), as (address, prefix length).
pub fn local_networks() -> Vec<(std::net::Ipv4Addr, u8)> {
    let Ok(nets) = sysinfo::Networks::new_with_refreshed_list() else { return Vec::new() };
    let mut out = Vec::new();
    for data in nets.values() {
        for n in data.ip_networks() {
            if let IpAddr::V4(a) = n.addr
                && !a.is_loopback()
                && !a.is_link_local()
            {
                out.push((a, n.prefix));
            }
        }
    }
    out
}

fn in_network(ip: std::net::Ipv4Addr, net: std::net::Ipv4Addr, prefix: u8) -> bool {
    let mask = if prefix == 0 { 0 } else { u32::MAX << (32 - prefix.min(32)) };
    (u32::from(ip) & mask) == (u32::from(net) & mask)
}

pub fn same_subnet(host: &str) -> bool {
    let Ok(ip) = host.split(':').next().unwrap_or("").parse::<std::net::Ipv4Addr>() else {
        return false;
    };
    local_networks().into_iter().any(|(net, prefix)| in_network(ip, net, prefix))
}

/// Best guess why a typed IP does not answer: other_network | no_answer.
pub fn explain_failure(host: &str) -> &'static str {
    if !host.is_empty() && !same_subnet(host) { "other_network" } else { "no_answer" }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn subnet_math() {
        let a = |s: &str| s.parse::<std::net::Ipv4Addr>().unwrap();
        assert!(in_network(a("192.168.1.50"), a("192.168.1.7"), 24));
        assert!(!in_network(a("192.168.2.50"), a("192.168.1.7"), 24));
        assert!(in_network(a("10.1.2.3"), a("10.9.9.9"), 8));
    }

    /// A speaker on 127.0.0.1 answering /api/ping as `name`; a "dead" one accepts and never answers.
    async fn fake(name: Option<&'static str>) -> String {
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let host = l.local_addr().unwrap().to_string();
        match name {
            Some(n) => {
                let app = axum::Router::new().route(
                    "/api/ping",
                    axum::routing::get(move || async move { axum::Json(serde_json::json!({"name": n, "proto": 3})) }),
                );
                tokio::spawn(async move { axum::serve(l, app).await.unwrap() });
            }
            None => {
                tokio::spawn(async move {
                    let mut held = Vec::new();
                    while let Ok((sock, _)) = l.accept().await {
                        held.push(sock);
                    }
                });
            }
        }
        host
    }

    #[tokio::test]
    async fn typed_ip_wins_and_a_dead_one_costs_little() {
        let (a, b, dead) = (fake(Some("MeowBox-A")).await, fake(Some("MeowBox-B")).await, fake(None).await);
        let cfg = |host: &str, last: &str| {
            let mut c = Config::default();
            (c.host, c.last_host) = (host.into(), last.into());
            c
        };
        let t = Duration::from_secs(3);
        let sp = find_speaker_with(&cfg(&a, &b), |_| {}, t).await.unwrap();
        assert_eq!((sp.name.as_str(), sp.how.as_str()), ("MeowBox-A", "manual"));
        let started = std::time::Instant::now();
        let sp = find_speaker_with(&cfg(&dead, &b), |_| {}, t).await.unwrap();
        assert_eq!((sp.name.as_str(), sp.how.as_str()), ("MeowBox-B", "last"));
        assert!(started.elapsed() < Duration::from_secs(2), "{:?}", started.elapsed());
        let sp = find_speaker_with(&cfg(&a, &dead), |_| {}, t).await.unwrap();
        assert_eq!(sp.how, "manual");
        let mut wrong = cfg(&a, &b);
        wrong.speaker = "MeowBox-B".into();
        assert_eq!(find_speaker_with(&wrong, |_| {}, t).await.unwrap().name, "MeowBox-B", "name must match");
        assert!(find_speaker_with(&cfg("", ""), |_| {}, t).await.is_none());
    }

    #[tokio::test]
    async fn bad_address_is_refused_without_network() {
        assert_eq!(ping_detail("not-an-ip").await, Err(PingError::BadAddress));
        assert_eq!(ping_detail("").await, Err(PingError::BadAddress));
    }
}
