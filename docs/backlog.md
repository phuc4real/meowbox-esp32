# Backlog

Work that is known and wanted but not planned for a version yet. When one is picked for a release, move it into that
release's notes and delete it here. Bigger product ideas (MeowBox Cloud, PC agent UI/UX, the rest of the theme pass)
live in [roadmap.md](roadmap.md).

## Features
- **HTTPS for the web page** (the 2026-11-29 review, S3): today the login, password and token travel in clear on the
  LAN. Needs a per-speaker certificate and a plan for the browser warning; decided to come later.
- **Code-sign the PC agent installer** (S8): SmartScreen says "Unknown publisher" until it is signed with a
  code-signing certificate.
- **Meow Coding: answer from the speaker.** Allow / Deny a Claude Code permission prompt by touching the cat tile
  (a blocking `PermissionRequest` hook in the agent and a message back from the speaker). The tile only shows it now.

## Memory
- **Why the `v6.1.x` IDF tags leave less internal RAM.** Measured 2026-11-26 (same code and `sdkconfig`): the 0.2.3
  release, built from IDF `release/v6.1` at `c43d665a`, has ~48 KB free when idle; built with the `v6.1.0` or `v6.1.1`
  tag it has ~12-14 KB (lowest 1.5-2.4 KB, DMA-capable free ~7 KB instead of ~40 KB). Find which of the 568 commits
  between `v6.1.1` and `c43d665a` makes the difference, so a later IDF update does not lose it again, and make
  `tools/release.py` refuse a tagged `v6.1.x` IDF.

## Performance
- **Minify the web UI** to get more room under the 30 KB first-load limit of `web/build.py` (30.3 KB of 30 in 0.3.1;
  25.4 KB in 0.3.3 after the less used pages moved to `pages.js`, loaded on demand). Measured 2026-11-28: a stdlib token minifier saves only 178 B after gzip (gzip already removes whitespace); esbuild
  with renaming saves ~1 KB of `app.js` but needs Node in the build. `lang/vi.json` (5.4 KB gzipped) may be the
  better place to cut.

## Checks on the device
- **24 h soak run** with `/run-meowbox` (radio, notifications, theme changes) plus the 0.2.0 hands-on checklist:
  buttons, battery, alarms, the setup hotspot, an unfamiliar Wi-Fi.
- **Battery: run it flat once** to calibrate the % scale (`components/apps/battery_app.c`, table in
  `hw/ostb_xiaozhi_3st.h`).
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

## Hardware
- **Which "free" GPIOs reach pads on the PCB** (`docs/pinmap.md`, pins marked `free*`).
