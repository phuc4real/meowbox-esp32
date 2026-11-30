# Backlog

Work that is known and wanted but not planned for a version yet. When one is picked for a release, move it into that
release's notes and delete it here; what is decided against goes under "Dropped" with the reason. Bigger product
ideas (MeowBox Cloud) live in [roadmap.md](roadmap.md).

## Features
- **Meow Coding: answer from the speaker.** Allow / Deny a Claude Code permission prompt by touching the cat tile
  (a blocking `PermissionRequest` hook in the agent and a message back from the speaker). The tile only shows it now.

## Performance
- **Minify the web UI** to get more room under the 30 KB first-load limit of `web/build.py` (30.3 KB of 30 in 0.3.1;
  25.4 KB in 0.3.3 after the less used pages moved to `pages.js`, loaded on demand). Measured 2026-11-28: a stdlib token minifier saves only 178 B after gzip (gzip already removes whitespace); esbuild
  with renaming saves ~1 KB of `app.js` but needs Node in the build. `lang/vi.json` (5.4 KB gzipped) may be the
  better place to cut.

## Checks on the device
- **24 h soak run** with `/run-meowbox` (radio, notifications, theme changes) plus the 0.2.0 hands-on checklist:
  buttons, battery, alarms, the setup hotspot, an unfamiliar Wi-Fi.
- **Battery: calibrate the % scale** (`raw_to_pct()` in `components/apps/battery_app.c`, table in
  `hw/ostb_xiaozhi_3st.h`). Run flat on 2026-11-30 (0.3.3, radio off, low brightness): 254 min from 100 % to the
  cut-off at ~3250 mV, which now turns the speaker off as it should (before 0.3.3 it ran on to 2.8-2.97 V); 4.2-4.6 h
  per charge across three runs. The per-minute log of that run was lost to the false-unplug bug fixed the same day,
  so whether the % falls evenly is still open: after the next full discharge, `py -3.14
  .claude/skills/run-meowbox/driver.py battery --csv bat.csv` and compare `pct` with `mv` over time. Also confirm
  the 15 % reminder and the "Battery low" notification show up (they are not kept after the cut-off's reboot).
- **Battery with Wi-Fi power save** on vs off while streaming (0.2.0 section 4.1), and the radio in a place with
  weak Wi-Fi.
- **PC agent installer** on a clean PC: install, uninstall (the Claude Code hooks must go too), reinstall.
- **0.3.3 flows not seen on the device yet**: holding the System tile's Wi-Fi button 10 s (new first password,
  everyone logged out), the speaker saying why a picked Wi-Fi failed (wrong password, network not found), the PC
  tile's hint while no agent is connected, an alarm actually ringing, the setup / update-progress / "Battery flat"
  screens, the station list's small-font fallback.
- **Firmware update edge cases** not tried yet (`docs/firmware_v0.2.0.md`, 3.2-3.5): a real rollback (an image that
  fails to start), Wi-Fi lost in the middle of the download, and the update refused with a low battery
  (`low_battery`, `components/apps/update_app.c`).
- **Clap level for the cat** (`clap_detect()` in `components/apps/system_app.c`): the thresholds (66 dB on the System
  tile scale, 20 dB over the background) are first guesses. Check that a clap at arm's length triggers it and that
  talking, a door or typing do not.

## Dropped
Decided 2026-11-30, so they are not proposed again:
- **HTTPS for the web page** (the 2026-11-29 review, S3): the speaker is reached by its LAN IP, with no domain to get
  a certificate for; a self-signed one would only add a browser warning.
- **Code-signing the PC agent installer** (S8): a code-signing certificate costs money every year, too much for a
  hobby project. SmartScreen's "Unknown publisher" stays; the README says how to get past it.
- **Finding the IDF commit behind the `v6.1.x` tags' smaller internal RAM** (~12-14 KB idle instead of ~48 KB,
  measured 2026-11-26): CLAUDE.md pins the `release/v6.1` branch at `c43d665a` or later, and the Docker build uses
  the same, which is enough.
- **Which "free" GPIOs reach pads on the PCB** (`docs/pinmap.md`, `free*`): the case is built too tightly to open
  without damaging it.
