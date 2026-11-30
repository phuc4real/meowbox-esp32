---
name: flash-speaker
description: Build the MeowBox firmware and put it on the speaker (USB on COM10 or OTA over Wi-Fi), then check the new image is the one running. Use after firmware or web UI changes that should be tried on the device, or when the user says flash, nạp, update the speaker / box, or wants to try a fix on the real hardware.
---

Build, flash and verify MeowBox on the speaker. `$ARGUMENTS` may say `ota` or `usb`; otherwise use USB when COM10
is present, OTA when it isn't. Paths are relative to the repo root unless a step says `firmware/`. The driver is
`.claude/skills/run-meowbox/driver.py` (`D` below); see `/run-meowbox` for `MEOWBOX_HOST` / `MEOWBOX_PASS`.

## 1. Regenerate what changed

Run only the generators whose sources changed (table in CLAUDE.md). Use `py -3.14`: the plain `python` on this PC
is 3.15 with no packages.
- themes: from `firmware/`, `py -3.14 tools/gen_themes.py`
- web UI: from `firmware/web/`, `node --check src/app.js` and `py -3.14 test_api.py` (must end `RESULT: ALL PASSED`),
  then from `firmware/`, `py -3.14 web/build.py` (the web UI is embedded in the app, so the app must be rebuilt)

## 2. Build

One PowerShell command (IDF isn't on PATH otherwise). Use the `release-v6.1` profile, not EIM's `v6.1` / `v6.1.1`
(CLAUDE.md, Environment: the `v6.1.x` tags build images with far less internal RAM):

```powershell
. C:\Espressif\tools\Microsoft.release-v6.1.PowerShell_profile.ps1 *> $null; cd firmware; idf.py build
```

If the build says the `build` directory was configured for another project, run `idf.py fullclean` first.
Stop and fix any build error before flashing. The build prints `meowbox.bin binary size ... (NN%) free`: it must fit
`ota_0`/`ota_1` (0x540000 = 5.25 MB).

Note the image's id, the first 9 hex digits of its ELF SHA256 (the same activation prefix, in `firmware/`):

```powershell
python -m esptool --chip esp32s3 image-info build\meowbox.bin | Select-String "ELF file SHA256"
```

## 3. Flash

**USB (default):** in `firmware/`, with the same activation prefix:

```powershell
idf.py -p COM10 -b 921600 flash
```

Use `flash`, not `app-flash`, for every change: it also rewrites `otadata` so the speaker boots `ota_0`. After an
update over the air the speaker runs from `ota_1`, and `app-flash` (which writes only `ota_0`) then changes nothing
on screen while looking successful. `flash` costs about a second more. None of this touches the `data` partition:
settings, Wi-Fi and the password survive. Never write over `backup/`, never run `erase-flash` unless the user asks.
If COM10 is busy (a `serial` or monitor holds it), say so instead of retrying in a loop.

**OTA** (no USB, or the user asked): the speaker installs only a firmware signed with the release key
(`~/.meowbox/ota-signing-key.pem`), refuses an older version (`409 older`: use USB) and refuses under 30 % battery
when not surely on USB (`409 low_battery`). From the repo root:

```bash
py -3.14 firmware/tools/sign_fw.py sign firmware/build/meowbox.bin   # -> firmware/build/meowbox-signed.bin
py -3.14 $D ota firmware/build/meowbox-signed.bin                    # {"ok": true} after ~50 s for 3.3 MB, then it reboots
```

The driver refuses an unsigned file before uploading. It reuses its cached session, which matters: the speaker keeps
4 sessions, so a separate curl login would log the user's browser out.

## 4. Verify

```bash
py -3.14 $D wait-up && py -3.14 $D status
```

- `elf` must equal the 9 hex digits from step 2. That is the check that the new image runs. `build` (compile date)
  is NOT: it comes from `esp_app_desc`, which is only recompiled on a clean build, so it stays e.g. `Nov 30 2026
  06:57` across rebuilds and flashes on the same day.
- `mode` is `sta` (on the home Wi-Fi), and `heap_min` is ~7.7 KB: it dips that low during boot by design
  (`docs/perf/results-0.2.0.md`); lower is a regression. For RAM after the change, `py -3.14 $D mem` (`int.free`
  ~53-59 KB idle).
- `elf` unchanged after USB: you probably ran `app-flash` on a speaker that runs `ota_1`; run `flash`. After OTA: a
  failed start rolls back to the previous slot. Read the boot log: `py -3.14 $D serial --secs 12 --grep
  "Loaded app|ELF file|starting|rollback|abort"` (opening COM10 reboots the speaker, which is what you want here;
  `idf.py monitor` needs an interactive terminal and hangs in an agent shell). `Loaded app from partition at offset
  0x20000` is `ota_0`, `0x560000` is `ota_1`.

Report what was flashed, how, and the values you checked (`elf`, `mode`, `heap_min`). Don't claim it works on the
device for anything you didn't observe (screen content, sound): say what remains for the user to look at, or check
it with `/run-meowbox` (`shot`, `ui-alive`).
