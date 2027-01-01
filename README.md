# Flipper Zero Sub-GHz Beacon Sweep

A passive multi-band Sub-GHz RF scanner for the Flipper Zero, written in C using the official Flipper Zero SDK (`Furi`, `GUI ViewDispatcher`, `SubGhz`, `Storage`, and `Notification` APIs).

The application sequentially sweeps all major Sub-GHz frequency and modulation bands (`315 MHz`, `433.92 MHz`, `868.35 MHz`, and `915 MHz`) in a background thread, collects deduplicated findings into a live browsable list, plays distinct frequency-coded audio and RGB LED alerts so you can identify the active band by ear, and logs all discoveries to CSV on the SD card.

---

## Technical Capabilities

### 1. Sequential Multi-Band Sub-GHz Sweep Engine (`scanner_engine.c`)
- **All Major Sub-GHz Bands & Modulations Included** (European 433/868 MHz bands enabled by default; 315/915 MHz and all individual targets toggleable in Settings):
  - `315.00 MHz` — `AM650` (`FuriHalSubGhzPresetOok650Async`)
  - `433.42 MHz` — `AM650` (`FuriHalSubGhzPresetOok650Async`, Somfy RTS)
  - `433.92 MHz` — `AM650` (`FuriHalSubGhzPresetOok650Async`) & `AM270` (`FuriHalSubGhzPresetOok270Async`, narrowband urban SNR)
  - `433.92 MHz` — `FM238` (`FuriHalSubGhzPreset2FSKDev238Async`) & `FM476` (`FuriHalSubGhzPreset2FSKDev476Async`)
  - `868.35 MHz` — `AM650` (`FuriHalSubGhzPresetOok650Async`), `FM238` (`FuriHalSubGhzPreset2FSKDev238Async`), & `FM476` (`FuriHalSubGhzPreset2FSKDev476Async`)
  - `868.80 MHz` — `FM238` (`FuriHalSubGhzPreset2FSKDev238Async`)
  - `915.00 MHz` — `FM476` (`FuriHalSubGhzPreset2FSKDev476Async`)
- **Configurable Dwell Time**: Adjustable per-band dwell duration (`5s` default, `10s`, `15s`, `30s`, `60s`) with automatic wrap-around.
- **Fast RSSI Sampling & Zero Heap Churn**: Samples CC1101 RSSI every `15 ms` to capture brief RF bursts and keeps the Sub-GHz environment/receiver initialized across band transitions for fast, leak-free switching.

### 2. Signal Decoding & Deduplication (`beacon_sweep_types.h`, `scanner_engine.c`)
- **Full Built-in Protocol Decoding + Keystores**: Uses Flipper Zero's complete `subghz_protocol_registry` and automatically loads SD card KeeLoq manufacturer keystores (`keeloq_mfcodes`, `keeloq_mfcodes_user`) and rainbow tables (`came_atomo`, `alutech_at_4n`, `nice_flor_s`) when available, maximizing decoded protocol recognition.
- **Optional RAW Carrier Fallback**: Disabled by default (`RAW Detect: OFF`) so only recognized, decoded protocol signals appear and alert. Enable `RAW Detect` in Settings to also log unrecognized carrier bursts above `RF Thresh` (default `-82 dBm`, adjustable `-90 dB` to `-65 dB`) as `RAW/Unknown`.
- **RAM-Safe Deduplicated Store**: Mutex-protected table capped at `48` unique findings (`BEACON_MAX_FINDINGS`) with FIFO eviction when full. Repeated detections update `last_seen`, `hit_count`, latest `RSSI`, and peak `RSSI` in place.

### 3. Band-Specific Audio, RGB LED & Vibration Alerts (`notifier.c`)
Each Sub-GHz band has its own distinct melody and RGB LED color so you immediately hear which band detected a signal:

| Band | New Finding Tone | Repeat Hit | RGB LED |
|---|---|---|---|
| **315 MHz** | Deep low rising chime (`392 Hz -> 494 Hz`) | Soft short blip (`392 Hz`) | Magenta |
| **433 MHz** | Warm low-mid rising chime (`523 Hz -> 659 Hz`) | Soft short blip (`523 Hz`) | Green |
| **868 MHz** | Crisp mid-high rising chime (`880 Hz -> 1109 Hz`) | Soft short blip (`880 Hz`) | Yellow |
| **915 MHz** | High bright double-ping (`1319 Hz -> 1760 Hz`) | Soft short blip (`1568 Hz`) | Cyan |

- Rate-limited alert cooldown (`250 ms` for new findings, `1200 ms` for repeat hits) prevents speaker spam.
- Subtle hardware LED blink indicates the currently scanned band and resets cleanly on pause/stop/exit.
- Backlight wakes on new findings with an optional short vibration pulse. `Sound Alerts`, `Repeat Beep` (to mute/unmute repeated hits of already-seen signals), and `Vibro` can all be toggled independently in Settings.

### 4. Multi-View GUI (`views/`)
- **Live List View**: Clean header bar with a 1 px divider showing active band, remaining dwell countdown, and unique count (`#N`), paired with a scrollable list (`315`/`433`/`868`/`915` | pixel-fitted label | RSSI) browsable freely while scanning continues. When empty, displays a **live RSSI readout and signal bar** so you can verify RF reception in real time.
- **Detail View (`OK`)**: Scrollable view showing protocol, signal kind (`Static`/`Dynamic`/`Sensor`/`RAW`), frequency, modulation, latest & peak RSSI, hit count, timestamp, decoded info, and hash, with an option to save decoded findings to the SD card (`OK`). Pressing `Back` returns to the live list without stopping the scan.
- **Settings Menu (`Left`)**: Control scan state (`Running`/`Paused`/`Stopped`), dwell time, `RAW Detect` (`ON`/`OFF`), RF threshold (`-90dB` to `-65dB`), individual toggles for all 11 Sub-GHz band/modulation targets, `Sound Alerts`, `Repeat Beep`, `Vibro`, `SD Logging`, `Auto Save` (`OFF`/`Static` default/`All`), and `Clear List`.

### 5. SD Card CSV Logging & Fault Recovery (`logger.c`, `scanner_engine.c`)
- **Timestamped CSV Output**: Logs to `/ext/apps_data/beacon_sweep/log_YYYYMMDD_HHMMSS.csv` with columns:
  `timestamp,frequency_mhz,modulation,protocol,label,rssi,hit_count,payload_info`
- **Crash-Safe & Fault-Tolerant Design**:
  - `SubGhzWorker` callbacks never perform SPI reads, FatFS writes, or notification calls directly; findings are passed via a non-blocking `FuriMessageQueue` to the scanner thread (`4 KB` stack) to prevent stack overflows and SPI bus contention.
  - Gracefully handles missing or removed SD cards (closes broken file handles cleanly and retries with a 5-second backoff).
  - Validates Sub-GHz frequencies and cleanly releases all radio, notification, and file handles on exit.

---

## Controls

| Screen | Button | Action |
|---|---|---|
| Live List | `Up` / `Down` | Scroll findings while scanning continues |
| Live List | `OK` | Open Detail View for selected finding |
| Live List | `Left` | Open Settings Menu |
| Live List | `Right` | Quick Pause / Resume scan |
| Live List | `Back` | Exit cleanly (flushes CSV, resets LED/radio) |
| Detail View | `Up` / `Down` | Scroll details |
| Detail View | `OK` | Save decoded finding to SD card |
| Detail View | `Back` | Return to Live List (scan keeps running) |
| Settings | `Left` / `Right` / `OK` | Modify settings or clear findings list |
| Settings | `Back` | Return to Live List |

---

## Installation (Precompiled `.fap`)

A precompiled binary built against official Flipper Zero Firmware **1.5.1 (API 88.2)** is included in this repository and on the [Releases](https://github.com/treefallsforest/flipper-beacon-scanner/releases) page:

- [`dist/beacon_sweep.fap`](dist/beacon_sweep.fap)

Copy `dist/beacon_sweep.fap` to your Flipper Zero SD card at:
```
/ext/apps/Sub-GHz/beacon_sweep.fap
```
Then launch it from **Apps -> Sub-GHz -> Sub-GHz Beacon Sweep**.

---

## Building from Source with `ufbt`

### Prerequisites
Install the Micro Flipper Build Tool (`ufbt`):
```bash
pip install --upgrade ufbt
```

Update the SDK to match your Flipper Zero firmware version:
```bash
ufbt update
```

### Build & Deploy
From the repository root:
```bash
# Compile dist/beacon_sweep.fap
ufbt

# Upload and launch directly on a USB-connected Flipper Zero
ufbt launch
```

---

## License

This project is licensed under the [MIT License](LICENSE).

## Legal Notice

This software is a passive receive-only Sub-GHz RF scanner with optional local SD card logging and file saving, intended strictly for educational, research, personal diagnostic, and authorized backup purposes. Ensure you comply with all applicable local radio, telecommunications, and privacy laws, and only capture or store signals from devices you own or are explicitly authorized to monitor.
