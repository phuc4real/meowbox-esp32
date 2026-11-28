"""Swipe FPS bench (docs/perf/swipe-fps.md). Flash a build with UI_SWIPE_BENCH 1 (components/ui/ui.c) first: it
swipes to the next tile every 2 s and logs each swipe's FPS. This opens the serial port (which reboots the speaker),
waits for it, plays a station at a low volume, switches the four themes every 26 s and prints the median FPS per theme.

  py -3.14 tools/swipe_bench.py --host 192.168.1.50 --pass <web password> [--port COM10] [--station 9] [--label x]

Needs pyserial. Volume, theme and night mode are restored at the end.
"""
import re, statistics, threading, time
import serial

import argparse, importlib.util, os
ap = argparse.ArgumentParser()
ap.add_argument("--host", required=True)
ap.add_argument("--pass", dest="pw", default=os.environ.get("MEOWBOX_PASS", "m3owb0x2026"))
ap.add_argument("--port", default="COM10")
ap.add_argument("--station", type=int, default=9, help="an MP3 stream (GET /api/config/radio)")
ap.add_argument("--label", default="")
a = ap.parse_args()
DRIVER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".claude", "skills", "run-meowbox", "driver.py")
spec = importlib.util.spec_from_file_location("driver", DRIVER)
drv = importlib.util.module_from_spec(spec); spec.loader.exec_module(drv)
host, pw, label = a.host, a.pw, a.label

lines, stop = [], threading.Event()
s = serial.Serial(a.port, 115200, timeout=0.2); s.dtr = False; s.rts = False


def reader():
    buf = b""
    while not stop.is_set():
        buf += s.read(4096)
        *ls, buf = buf.split(b"\n")
        for ln in ls:
            lines.append((time.time(), ln.decode("utf-8", "replace").rstrip()))


threading.Thread(target=reader, daemon=True).start()
sp = drv.Speaker(host, "meowbox", pw)
for _ in range(60):
    try:
        sp.login(); sp.call("GET", "/api/status"); break
    except Exception:
        time.sleep(2)
vol0 = sp.call("GET", "/api/config/radio").get("vol", 55)
theme0 = sp.call("GET", "/api/config/display").get("theme", "swiss")
sp.call("PUT", "/api/config/display", {"night_mode": "off"})
sp.call("POST", "/api/radio/play", {"cmd": "vol", "vol": 15})
sp.call("POST", "/api/radio/play", {"cmd": "play", "id": a.station})
for _ in range(20):
    if (sp.call("GET", "/api/status").get("play") or {}).get("st") == "play": break
    time.sleep(1)
windows = []
for th in ["swiss", "cyberpunk", "zen", "brutal"]:
    sp.call("PUT", "/api/config/display", {"theme": th})
    t0 = time.time(); time.sleep(26); windows.append((th, t0 + 2, time.time()))
sp.call("POST", "/api/radio/play", {"cmd": "stop"})
sp.call("POST", "/api/radio/play", {"cmd": "vol", "vol": vol0})
sp.call("PUT", "/api/config/display", {"theme": theme0, "night_mode": "auto"})
stop.set(); time.sleep(0.5); s.close()

rx = re.compile(r"swipe: (\d+) frames in (\d+) ms = ([\d.]+) fps, slowest (\d+) ms, theme (\w+)")
under = sum(1 for _, ln in lines if "underrun" in ln)
print(f"== {label}  (underruns during run: {under})")
for th, t0, t1 in windows:
    f = [float(m.group(3)) for t, ln in lines if t0 <= t <= t1 and (m := rx.search(ln))]
    slow = [int(m.group(4)) for t, ln in lines if t0 <= t <= t1 and (m := rx.search(ln))]
    print(f"{th:<10} n={len(f):>2}  median {statistics.median(f) if f else 0:5.1f} fps  "
          f"min {min(f) if f else 0:5.1f}  max {max(f) if f else 0:5.1f}  slowest frame {max(slow) if slow else 0} ms")
