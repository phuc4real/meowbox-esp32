"""Heavy soak on a running speaker (docs/perf/results-0.3.1.md): five stations, each started with three stop/play
cycles, /api/status every 2 s, a screenshot and a notification every 10 s, an audio notification every 60 s, a theme
change every 75 s, a frozen-UI check every 60 s, one update check. Prints request counts, errors, latencies and the
speaker's uptime at the end (a reset shows as a short uptime). Run tools/memwatch.py next to it for the memory side.

  py -3.14 tools/soak.py --host 192.168.1.50 --pass <web password> [--minutes 12.5] [--stations 9,11,12,14,13]

Station ids come from GET /api/config/radio. Volume, theme and night mode are restored at the end.
"""
import io, json, math, struct, time, wave
from collections import Counter

import argparse, importlib.util, os
ap = argparse.ArgumentParser()
ap.add_argument("--host", required=True)
ap.add_argument("--pass", dest="pw", default=os.environ.get("MEOWBOX_PASS", "m3owb0x2026"))
ap.add_argument("--minutes", type=float, default=12.5)
ap.add_argument("--stations", default="9,11,12,14,13", help="station ids, one segment each")
a = ap.parse_args()
DRIVER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".claude", "skills", "run-meowbox", "driver.py")
spec = importlib.util.spec_from_file_location("driver", DRIVER)
drv = importlib.util.module_from_spec(spec); spec.loader.exec_module(drv)
HOST, PW, MINUTES = a.host, a.pw, a.minutes
sp = drv.Speaker(HOST, "meowbox", PW); sp.login()

ok, err, notes = Counter(), Counter(), []
def call(kind, *a, **k):
    t0 = time.time()
    try:
        r = sp.call(*a, **k); ok[kind] += 1; return r
    except (SystemExit, Exception) as e:
        err[kind] += 1; notes.append(f"{time.strftime('%H:%M:%S')} {kind}: {str(e)[:120]}"); return None
    finally:
        lat[kind].append(time.time() - t0)
lat = {k: [] for k in ("status", "shot", "notify", "audio", "radio", "theme", "debug", "update")}

def tone():
    b = io.BytesIO()
    with wave.open(b, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(16000)
        w.writeframes(b"".join(struct.pack("<h", int(3000 * math.sin(2 * math.pi * 660 * i / 16000))) for i in range(16000)))
    return b.getvalue()
WAV = tone()

orig = call("theme", "GET", "/api/config/display") or {}
vol0 = (call("radio", "GET", "/api/config/radio") or {}).get("vol", 55)
call("radio", "POST", "/api/radio/play", {"cmd": "vol", "vol": 20})
stations, themes = [int(x) for x in a.stations.split(",")], ["cyberpunk", "zen", "brutal", "swiss"]
seg = MINUTES * 60 / len(stations)
start = time.time(); end = start + MINUTES * 60
nxt = dict(status=0, shot=0, notify=5, audio=30, theme=75, alive=60, update=200)
st_i, n_shot, n_theme, lv_min, states = -1, 0, 0, 999, Counter()
call("update", "POST", "/api/update/check", {})
while time.time() < end:
    now = time.time() - start
    i = int(now // seg)
    if i != st_i and i < len(stations):
        st_i = i
        for _ in range(3):
            call("radio", "POST", "/api/radio/play", {"cmd": "play", "id": stations[i]}); time.sleep(4)
            call("radio", "POST", "/api/radio/play", {"cmd": "stop"}); time.sleep(2)
        call("radio", "POST", "/api/radio/play", {"cmd": "play", "id": stations[i]})
        continue
    if now >= nxt["status"]:
        s = call("status", "GET", "/api/status")
        if s: states[(s.get("play") or {}).get("st", "?")] += 1
        nxt["status"] = now + 2
    if now >= nxt["shot"]:
        call("shot", "GET", f"/api/screenshot?tile={n_shot % 5}", timeout=40); n_shot += 1; nxt["shot"] = now + 10
    if now >= nxt["notify"]:
        call("notify", "POST", "/api/notify", {"title": "soak", "text": f"t={int(now)}s", "duration": 4})
        nxt["notify"] = now + 10
    if now >= nxt["audio"]:
        call("audio", "POST", "/api/notify/audio?title=soak", raw=WAV, ctype="audio/wav"); nxt["audio"] = now + 60
    if now >= nxt["theme"]:
        call("theme", "PUT", "/api/config/display", {"theme": themes[n_theme % 4]}); n_theme += 1; nxt["theme"] = now + 75
    if now >= nxt["alive"]:
        a = call("debug", "GET", "/api/debug"); time.sleep(3); b = call("debug", "GET", "/api/debug")
        if a and b and b["rt_total"] > a["rt_total"]:
            ra = {t["name"]: t["rt"] for t in a["tasks"]}
            lv = next((100 * (t["rt"] - ra.get(t["name"], 0)) / (b["rt_total"] - a["rt_total"]) for t in b["tasks"]
                       if t["name"] == "taskLVGL"), 0)
            lv_min = min(lv_min, lv)
            if lv <= 0: notes.append(f"FROZEN at {int(now)}s")
        nxt["alive"] = now + 60
    if now >= nxt["update"]:
        call("update", "GET", "/api/update"); nxt["update"] = now + 10 ** 9
    time.sleep(0.2)

call("radio", "POST", "/api/radio/play", {"cmd": "stop"})
call("radio", "POST", "/api/radio/play", {"cmd": "vol", "vol": vol0})
call("theme", "PUT", "/api/config/display", {"theme": orig.get("theme", "swiss"), "night_mode": orig.get("night_mode", "auto")})
s = call("status", "GET", "/api/status") or {}
p = lambda v: round(sorted(v)[int(len(v) * 0.95) - 1], 2) if v else None
print(json.dumps({"ok": ok, "err": err, "play_states": states, "lvgl_min_pct": round(lv_min, 1),
                  "latency_p95_s": {k: p(v) for k, v in lat.items()}, "latency_max_s": {k: round(max(v), 2) for k, v in lat.items() if v},
                  "end_status": {k: s.get(k) for k in ("ver", "up", "heap", "pc")}, "notes": notes[:40]}, indent=1))
