# Performance results, v0.3.1 and the changes after it (2026-11-28)

Built with ESP-IDF `release/v6.1` at `c43d665a`. Home Wi-Fi, RSSI -53 to -66 dBm, PC agent connected. Memory from
`firmware/tools/memwatch.py` every 5 s; load from `firmware/tools/soak.py` (new; the same scenario as 0.2.4, scripted):
five stations (MANGORADIO, Lofi 24/7, Gensokyo Radio, a YouTube station through the PC relay, Jazz Sakura), each
started with three stop/play cycles, `/api/status` every 2 s, a screenshot and a notification every 10 s, an audio
notification every 60 s, a theme change every 75 s, a frozen-UI check every 60 s, one update check; 12.5 min.

Three builds, one soak each:

1. **0.3.1** (`4f2d250`, after the theme fixes), `v031-heavy.csv`.
2. **PSRAM** (`2ba47f6`): the decoder's stack 4096 → 5120 bytes (it had 1.5 KB left in run 1); static buffers moved to
   PSRAM with `EXT_RAM_BSS_ATTR` (notification queue and history, the player's resample buffer and names, the battery
   window, the Wi-Fi list, the update manifest), `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY` (which also moves the
   `.bss` of lwIP, net80211 and pp, ~16 KB), mDNS memory in PSRAM, the `mic` and `sfx` task stacks in PSRAM. Internal
   `.bss` went from 41.4 KB to 10.6 KB. `v031-psram-heavy.csv`.
3. **48-row draw buffers, 80 MHz LCD clock** (on top of 2; see [swipe-fps.md](swipe-fps.md)): two 28 KB draw buffers
   instead of two 14 KB ones. `v031-buf48-heavy.csv`.

| | 1. 0.3.1 | 2. PSRAM | 3. + 48-row buffers |
|---|---|---|---|
| Internal RAM free, idle after boot | 49.3 KB | 80.6 KB | 58.7 KB |
| Internal RAM free, lowest under load | 41.9 KB¹ | **71.6 KB** | **50.0 KB** |
| Internal RAM free, median under load | 42.6 KB | 72.1 KB | 50.4 KB |
| Largest free block, lowest | 32.8 KB | 63.5 KB | 41.0 KB |
| Request errors | 0 of 511 | 0 of 512 | 0 of 479 |
| UI starved (frozen-UI check) | 0 of 12 | 0 of 12 | 0 of 12 |
| Watchdog / panic / reset | none | none | none |
| `decode` peak CPU / lowest free stack | 16 % / 1572 B | 16 % / 2604 B | 16 % / 3100 B |
| `fetch` peak CPU (TLS during the stop/play bursts) | 85 % | 56 % | 68 % |
| `taskLVGL` peak CPU | 43 % | 46 % | 36 % |

¹ Measured after the speaker had already run screenshots and theme changes for a while. A second run of the same
build after a fresh boot (with only the decoder stack change) had its lowest at 39.9 KB in one sample, median 41.5 KB.

p95 latency in every run: `/api/status` ≤ 0.27 s, screenshot ≤ 1.5 s, everything else ≤ 0.33 s.

`mic` and `sfx` with their stacks in PSRAM use the same CPU as before (2.5 % and 1.5 % at peak); the mic level bars
and the notification chime work.
