<!--
GitHub release body for MeowBox. Copy this file outside the repo (it holds no secrets, but the copy is per release),
replace every TODO, delete the sections that don't apply, and pass it to release.py:

  python tools/release.py --notes notes.json --body body.md --agent ../pc-agent/packaging/build/MeowBoxAgent-Setup-<ver>.exe --publish

release.py replaces {ver} with PROJECT_VER, drops these <!- - - -> comments, and refuses to publish while "TODO" is
left. The short vi/en lines the speaker's web page shows go in notes.json, not here.

How to write it (as in 0.2.2 and 0.3.0):
- English, for someone who owns the speaker: what they will notice, what they must do. No internals unless a reader
  acts on them (a file name, a setting, a button).
- "What's new": one bullet per feature, a **bold lead** of a few words, then one to three sentences. Most visible first.
- "Fixes": one line per symptom the user could have seen ("X did Y"), grouped by area with a "Radio:" style prefix.
- Facts come from the code and the commits since the last tag (`git log v<prev>..HEAD`), the same pass as
  /release-docs; numbers (FPS, RAM, sizes) from docs/perf/results-<ver>.md or a measurement, never from memory.
- Wrap at 120 columns like the rest of the docs; GitHub joins the lines.
-->
MeowBox firmware and PC agent **{ver}**.

<!-- Only when this release breaks something the reader must act on (an agent protocol bump, a reset password, a lost
setting). Delete the section otherwise. -->
## Update the PC agent too
TODO: what stops working until they act, and the exact steps (install `MeowBoxAgent-Setup-{ver}.exe`, then ...).

## What's new
- **TODO lead**: TODO what changed for the user, and where to find it (screen, web page → Settings → ..., tray menu).
- **PC agent**: TODO.

## Fixes
- TODO area: what the user saw, now fixed.

<!-- Keep when docs/perf/results-{ver}.md exists; delete otherwise. -->
Performance under heavy load: `docs/perf/results-{ver}.md`.

## Install
- **Speaker on 0.2.x or later**: web page → Settings → System → Check now → Update now.
- **Speaker on 0.1.0**: upload `meowbox-{ver}.bin` under "Firmware update" on the web page.
- **PC agent**: Settings in the agent's window offers the update, or run `MeowBoxAgent-Setup-{ver}.exe`. Windows may
  say "Unknown publisher": *More info → Run anyway*.

`manifest.json` is what the speaker reads to find updates, and `SHA2-256SUMS` is what the agent checks its updates
against. Please leave both in the release.
