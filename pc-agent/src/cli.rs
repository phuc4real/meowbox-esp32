//! Command line (meowbox.exe): run / notify / say / wifi-setup / tools / coding / config. With no command it runs
//! the headless agent. Messages are in English (src/ui/strings.rs: the window and tray follow the language setting);
//! each failure says what to do next.

use crate::config::{Config, SharedConfig};
use crate::state::SharedState;
use clap::{Parser, Subcommand, ValueEnum};
use std::path::PathBuf;

#[derive(Parser, Debug)]
#[command(name = "meowbox", about = format!("MeowBox PC agent {}", crate::VERSION), version = crate::VERSION)]
pub struct Cli {
    /// config file (default %APPDATA%\MeowBox\agent.json)
    #[arg(long, global = true)]
    pub config: Option<PathBuf>,
    /// the speaker's IP[:port], instead of the saved one
    #[arg(long, global = true)]
    pub host: Option<String>,
    #[arg(short, long, global = true)]
    pub verbose: bool,
    #[command(subcommand)]
    pub cmd: Option<Cmd>,
}

#[derive(Subcommand, Debug)]
pub enum Cmd {
    /// run the agent without a window
    Run {
        /// no YouTube relay
        #[arg(long)]
        no_relay: bool,
        /// do not update yt-dlp
        #[arg(long)]
        no_update: bool,
    },
    /// send a notification
    Notify {
        title: String,
        #[arg(default_value = "")]
        text: String,
        #[arg(long, value_enum, default_value = "chime")]
        sound: Sound,
        #[arg(long, value_enum, default_value = "normal")]
        priority: Priority,
        #[arg(long, default_value_t = 10)]
        duration: i64,
    },
    /// speak a sentence with Windows TTS on the speaker
    Say {
        text: String,
        /// part of a voice name or language, e.g. 'An' or 'vi-VN'
        #[arg(long)]
        voice: Option<String>,
        /// only save the WAV to this file
        #[arg(long)]
        save: Option<PathBuf>,
    },
    /// open/close the speaker's setup hotspot MeowBox-XXXX (closes by itself after 10 min unused)
    #[command(name = "wifi-setup")]
    WifiSetup {
        #[arg(value_enum, default_value = "on")]
        action: OnOff,
    },
    /// yt-dlp and ffmpeg for the YouTube relay: show versions / get the latest yt-dlp
    Tools {
        #[arg(value_enum, default_value = "status")]
        action: ToolsAction,
    },
    /// Meow Coding: add/remove the Claude Code hooks that show your sessions on the speaker's cat screen
    Coding {
        #[arg(value_enum, default_value = "status")]
        action: CodingAction,
    },
    /// show or change the settings
    Config {
        /// the speaker's IP[:port] (shown on its System screen)
        #[arg(long = "set-host", value_name = "HOST")]
        set_host: Option<String>,
        /// connect only to the speaker with this name, e.g. MeowBox-1A2B ('' = any)
        #[arg(long)]
        speaker: Option<String>,
        /// the notify token (speaker's web page > Notifications)
        #[arg(long)]
        token: Option<String>,
        #[arg(long)]
        relay_port: Option<u16>,
    },
}

#[derive(ValueEnum, Clone, Copy, Debug)]
pub enum Sound {
    Chime,
    Alert,
    None,
}

#[derive(ValueEnum, Clone, Copy, Debug)]
pub enum Priority {
    Low,
    Normal,
    High,
}

#[derive(ValueEnum, Clone, Copy, Debug, PartialEq)]
pub enum OnOff {
    On,
    Off,
    Status,
}

#[derive(ValueEnum, Clone, Copy, Debug)]
pub enum ToolsAction {
    Status,
    Update,
}

#[derive(ValueEnum, Clone, Copy, Debug)]
pub enum CodingAction {
    Install,
    Uninstall,
    Status,
}

fn enum_name<T: ValueEnum>(v: T) -> String {
    v.to_possible_value().map(|p| p.get_name().to_owned()).unwrap_or_default()
}

fn fail(msg: impl std::fmt::Display, code: i32) -> ! {
    eprintln!("{msg}");
    std::process::exit(code)
}

async fn speaker_host(cfg: &Config) -> String {
    if cfg.token.is_empty() {
        fail(
            "No token yet. Copy it from the speaker's web page (Notifications) and run: meowbox config --token <token>",
            2,
        )
    }
    match crate::discovery::find_speaker(cfg, |_| {}).await {
        Some(sp) => sp.host,
        None if cfg.known_host().is_empty() => {
            fail("No speaker set. Run: meowbox config --set-host <IP> (the IP is on the speaker's System screen)", 1)
        }
        None => fail(
            format!(
                "No MeowBox answers at {}. Is it on and on this network? If its IP changed: meowbox config --set-host <IP>",
                cfg.known_host()
            ),
            1,
        ),
    }
}

/// The speaker's answer in words; exits 1 on an error.
fn report(code: u16, text: &str, ok: &str) {
    match code {
        200 => println!("{ok}"),
        401 => fail(
            "The speaker refused the token. Copy the current one from its web page (Notifications) and run: meowbox config --token <token>",
            1,
        ),
        429 => fail("The speaker's queue is full (10 notifications). Try again in a moment.", 1),
        413 => fail("Too big for the speaker (at most 1 MB).", 1),
        _ => {
            let err = serde_json::from_str::<serde_json::Value>(text)
                .ok()
                .and_then(|j| j.get("err").and_then(|e| e.as_str()).map(str::to_owned))
                .unwrap_or_else(|| text.to_owned());
            fail(format!("The speaker answered {code}: {err}"), 1)
        }
    }
}

async fn post(cfg: &Config, path: &str, body: Vec<u8>, ctype: &str, ok: &str) {
    let host = speaker_host(cfg).await;
    match crate::speaker_api::speaker_request(&host, path, &cfg.token, Some((body, ctype))).await {
        Ok((code, text)) => report(code, &text, ok),
        Err(e) => fail(format!("Lost the speaker at {host}: {e}"), 1),
    }
}

/// "abcd…" for printing a token
fn masked(t: &str) -> String {
    if t.is_empty() { String::new() } else { format!("{}…", t.chars().take(4).collect::<String>()) }
}

fn rt() -> tokio::runtime::Runtime {
    tokio::runtime::Builder::new_current_thread().enable_all().build().expect("tokio runtime")
}

pub fn main() {
    let cli = Cli::parse();
    crate::log::setup(cli.verbose, false, &crate::app_dir());
    let path = cli.config.clone().unwrap_or_else(crate::config_path);
    let mut cfg = Config::load(&path);
    let cmd = cli.cmd.unwrap_or(Cmd::Run { no_relay: false, no_update: false });

    match cmd {
        Cmd::Config { set_host, speaker, token, relay_port } => {
            if let Some(v) = set_host {
                cfg.host = v;
            }
            if let Some(v) = speaker {
                cfg.speaker = v;
            }
            if let Some(v) = token {
                cfg.token = v;
            }
            if let Some(v) = relay_port {
                cfg.relay_port = v;
            }
            if let Err(e) = cfg.save(&path) {
                fail(format!("{}: {e}", path.display()), 1);
            }
            let mut map = cfg.to_map();
            if let Some(serde_json::Value::String(t)) = map.get("token") {
                map.insert("token".into(), serde_json::Value::String(masked(t)));
            }
            let text = serde_json::to_string_pretty(&serde_json::Value::Object(map)).unwrap_or_default();
            println!("{}\n{text}", path.display());
            return;
        }
        Cmd::Coding { action } => {
            let port = cfg.coding_port;
            let r = match action {
                CodingAction::Install => crate::coding::hooks::install(port),
                CodingAction::Uninstall => crate::coding::hooks::uninstall(),
                CodingAction::Status => Ok(()),
            };
            if let Err(e) = r {
                fail(format!("{}: {e}", crate::coding::claude_settings().display()), 1);
            }
            let on = crate::coding::hooks::hooks_installed();
            println!(
                "Meow Coding hooks {} in {}",
                if on { "on" } else { "off" },
                crate::coding::claude_settings().display()
            );
            if on && matches!(action, CodingAction::Install) {
                println!("Start a new Claude Code session: running ones keep their old settings.");
                if crate::coding::hooks::own_status_line() {
                    println!(
                        "Your own Claude Code status line stays, so the 5-hour limit is not shown on the speaker."
                    );
                }
            }
            return;
        }
        Cmd::Tools { action } => {
            rt().block_on(async {
                let dir = crate::tools::ytdlp::root();
                match action {
                    ToolsAction::Update => match crate::tools::ytdlp::update(|step| println!("… {step}")).await {
                        Ok(v) => println!("yt-dlp {v} -> {}", dir.display()),
                        Err(e) => fail(format!("yt-dlp: {e}"), 1),
                    },
                    ToolsAction::Status => {
                        let v = crate::tools::ytdlp::version().unwrap_or_else(|| "not installed".into());
                        let latest = crate::tools::ytdlp::latest().await.unwrap_or_else(|| "?".into());
                        println!("yt-dlp: {v} ({}), latest on GitHub: {latest}", dir.display());
                        let ff = crate::tools::ffmpeg::status();
                        match ff.path {
                            Some(p) => println!(
                                "ffmpeg: {} ({})",
                                crate::tools::ffmpeg::version().unwrap_or_default(),
                                p.display()
                            ),
                            None => {
                                println!("ffmpeg: none yet (downloaded the first time a YouTube live stream plays)")
                            }
                        }
                    }
                }
            });
            return;
        }
        _ => {}
    }
    let host_given = cli.host.is_some();
    if let Some(h) = cli.host {
        cfg.host = h;
        cfg.last_host.clear();
        cfg.speaker.clear();
    }

    match cmd {
        Cmd::Run { no_relay, no_update } => {
            tracing::info!("MeowBox Agent {} starting (headless)", crate::VERSION);
            let opts = crate::link::Options { relay: !no_relay, ytdlp_update: !no_update, ..Default::default() };
            // with --host, nothing the run learns (last_host, speaker name) is written over the saved config
            let shared = if host_given { SharedConfig::in_memory(cfg) } else { SharedConfig::new(cfg, path) };
            crate::link::run_forever(shared, SharedState::default(), opts);
        }
        Cmd::Notify { title, text, sound, priority, duration } => {
            let body = serde_json::json!({"title": title, "text": text, "sound": enum_name(sound),
                "priority": enum_name(priority), "duration": duration});
            rt().block_on(post(&cfg, "/api/notify", body.to_string().into_bytes(), "application/json", "Sent."));
        }
        Cmd::WifiSetup { action } => rt().block_on(async {
            if action == OnOff::Status {
                let host = speaker_host(&cfg).await;
                match crate::speaker_api::speaker_request(&host, "/api/wifi/portal", &cfg.token, None).await {
                    Ok((200, text)) => {
                        let on = serde_json::from_str::<serde_json::Value>(&text)
                            .ok()
                            .and_then(|j| j.get("on").and_then(|v| v.as_bool()))
                            .unwrap_or(false);
                        println!("Setup hotspot {}", if on { "open" } else { "closed" });
                    }
                    Ok((code, text)) => report(code, &text, ""),
                    Err(e) => fail(format!("Lost the speaker at {host}: {e}"), 1),
                }
            } else {
                let on = action == OnOff::On;
                let body = serde_json::json!({"on": on}).to_string().into_bytes();
                let ok = if on {
                    "Setup hotspot open: its password is on the speaker's screen."
                } else {
                    "Setup hotspot closed."
                };
                post(&cfg, "/api/wifi/portal", body, "application/json", ok).await;
            }
        }),
        Cmd::Say { text, voice, save } => rt().block_on(async {
            crate::win::com_init();
            let wav = match crate::tts::tts_wav(&text, voice.as_deref()).await {
                Ok(w) => w,
                Err(e) => fail(format!("TTS: {e}"), 1),
            };
            if let Some(p) = save {
                if let Err(e) = std::fs::write(&p, &wav) {
                    fail(format!("{}: {e}", p.display()), 1);
                }
                println!("saved {} bytes -> {}", wav.len(), p.display());
            } else {
                let title: String = text.chars().take(60).collect();
                let q: String = url_encode(&title);
                post(&cfg, &format!("/api/notify/audio?title={q}"), wav, "audio/wav", "Sent.").await;
            }
        }),
        _ => unreachable!(),
    }
}

/// application/x-www-form-urlencoded value (Python's urlencode: space → +).
pub fn url_encode(s: &str) -> String {
    let mut out = String::new();
    for b in s.bytes() {
        match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' | b'.' | b'~' => out.push(b as char),
            b' ' => out.push('+'),
            _ => out.push_str(&format!("%{b:02X}")),
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v(a: &[&str]) -> Vec<String> {
        a.iter().map(|s| s.to_string()).collect()
    }

    #[test]
    fn parses_like_argparse() {
        let c = Cli::parse_from(v(&["meowbox", "notify", "Build done", "--sound", "alert", "--host", "1.2.3.4"]));
        assert_eq!(c.host.as_deref(), Some("1.2.3.4"));
        match c.cmd {
            Some(Cmd::Notify { title, text, sound, priority, duration }) => {
                assert_eq!((title.as_str(), text.as_str(), duration), ("Build done", "", 10));
                assert_eq!((enum_name(sound), enum_name(priority)), ("alert".into(), "normal".into()));
            }
            other => panic!("{other:?}"),
        }
        let c = Cli::parse_from(v(&["meowbox", "wifi-setup"]));
        assert!(matches!(c.cmd, Some(Cmd::WifiSetup { action: OnOff::On })));
        let c = Cli::parse_from(v(&["meowbox", "config", "--set-host", "1.2.3.4", "--relay-port", "9000"]));
        assert!(matches!(c.cmd, Some(Cmd::Config { relay_port: Some(9000), .. })));
    }

    #[test]
    fn url_encoding() {
        assert_eq!(url_encode("Xin chào bạn"), "Xin+ch%C3%A0o+b%E1%BA%A1n");
    }
}
