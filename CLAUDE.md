# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

A desk gadget: an ESP32 with a round 240×240 GC9A01 display (`firmware/`) plus a Python agent that runs on the Windows PC and feeds it data (`pc/`) and an Android app that controls and configures it (`android/`). The owner communicates in Ukrainian; all on-screen text is Ukrainian, code and comments are English.

The device has two scenarios, chosen automatically by whether PC data is arriving:

- **PC online** — two screens, flipped with the button: telemetry (CPU / GPU / RAM rings, GPU temperature, network speed) and Claude plan limits (weekly Fable as the main ring, 5-hour session and weekly all-models below).
- **PC offline** — the clock screen with weather and air raid status. Full-screen air raid / all-clear notices appear over any screen in both scenarios.

The Android app controls the device over the home Wi-Fi: it switches screens, sets brightness and the night schedule, edits Wi-Fi / alerts / weather / timezone, and updates both itself and the firmware from GitHub releases. Bluetooth is used only for first-time setup, opened with a 1.5-second press of the button.

Planned but not built: power outage schedule (no API yet).

## Commands

PlatformIO is installed but not on PATH. Run from `firmware/`:

```powershell
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run                                  # build
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -t upload --upload-port COM5     # build + flash
python tools\make_fonts.py                                                                  # regenerate src/fonts_limits.h
```

PC agent (needs `psutil`, `pyserial`; `nvidia-smi` for GPU stats):

```powershell
python pc\agent.py COM5    # UDP broadcast + USB serial
python pc\agent.py         # UDP only
```

Android app, from `android/`. The JDK, Android SDK and Gradle live in `%USERPROFILE%\Android` (`jdk-17`, `Sdk`, `gradle-8.9`); nothing is on PATH and `JAVA_HOME` is not set globally. `android/local.properties` (git-ignored) points at the SDK.

```powershell
$env:JAVA_HOME = "$env:USERPROFILE\Android\jdk-17"; .\gradlew.bat assembleRelease    # -> app\build\outputs\apk\release\app-release.apk
```

Releases: the version of both the app and the firmware is the `VERSION` file at the repo root (`major.minor.patch`). To ship, bump it, commit, push, then run `tools\release.ps1`: it builds both, and publishes `pc-monitor.apk` and `firmware.bin` as GitHub release `v<version>` on `xakmen/pc-monitor-display`. That release is what the app offers as an update, so publishing one reaches the owner's phone and device.

The release APK is signed with `android/release.keystore` (password in `android/keystore.properties`, both git-ignored). Android only installs an update signed with the same key as the installed app: never regenerate the keystore, and a debug build cannot be installed over a release one.

There are no tests and no linter.

## Working with the physical device

- The board is on **COM5** (CP210x). Only one program can hold the port: flashing fails while the agent runs with `COM5`. The owner usually runs the agent in their own terminal — ask them to stop it with Ctrl+C rather than killing it. Force-killing the agent has left the USB bridge hung (uploads fail with "No serial data received") until the cable was replugged.
- An upload right after the port is released can fail once with "port doesn't exist"; retry.
- You cannot see the display or the phone. Layout changes need a photo from the owner to confirm; say so instead of claiming a screen looks right.
- To read the board's log without resetting it, open the port with DTR and RTS low (as `open_serial()` in the agent does).
- The firmware uses the `min_spiffs.csv` partition table (two 1.9 MB app slots, about 68% used); with NimBLE it no longer fits the default 1.25 MB slot.

## Architecture

### Wire protocol (agent → board)

One ASCII line per second, `key=value;key=value\n`, sent identically over USB serial and as a UDP broadcast on port 4210. The board parses both in `handleLine()` and ignores unknown keys, so new fields are added on both sides without versioning. Current keys: `cpu`, `ram`, `gpu`, `gput` (percent / °C), `down`, `up` (preformatted speed strings), and the Claude limits `l5`, `lw`, `lf` (percent used) with `l5r`, `lwr`, `lfr` (minutes until reset); `-1` means unknown. Lines must stay under 300 bytes (serial and UDP buffer size).

Nothing travels board → PC except debug prints on serial.

### Firmware (`firmware/src/main.cpp`, single file)

- Cooperative main loop of `poll*()` functions; none may block for long. The exception is the weather fetch (HTTPS, every 15 min) which blocks the loop briefly. Air raid polling runs in its own FreeRTOS task on core 0 (`alertTask`) and hands its result to the loop through the `volatile alertFetched`.
- **PC presence** is `pcConnected()`: a line arrived within `kPcTimeoutMs`. The first line after a gap switches to the telemetry screen; a timeout falls back to the clock and clears `pc`.
- **Timestamps** are stored as `millis() | 1` with `0` meaning "never". Such a value can be 1 ms in the future, so always measure age with `since()`; a plain `millis() - mark` wraps to ~49 days and once caused the PC screens to drop back to the clock.
- **Rendering** is incremental: each `draw*Screen()` keeps `static` copies of what it last drew and repaints only changed regions, clearing them with `fillRect` first. `forceRedraw` (set by `showScreen()`) repaints everything after a `fillScreen`. Full-screen notices set `messageUntilMs`; while it is non-zero `render()` does nothing and `pollMessage()` restores the right screen afterwards.
- **Geometry**: everything is laid out by hand for a circle of radius 120 centred at `kC`. Gauges are 270° arcs open at the bottom (`drawGauge`), so text placed low on the screen sits in that gap; check any new element against both the ring's inner radius and the round edge. TFT_eSPI arc angles start at 6 o'clock and run clockwise.
- **Fonts**: three families are in use. TFT_eSPI built-in bitmap fonts (ASCII only) for numbers on the telemetry and clock screens; `fonts_uk.h` (DejaVu Sans Bold VLW, 15 and 20 px, Ukrainian) for text on those screens and the notices; `fonts_limits.h` (Noto Sans VLW, generated by `tools/make_fonts.py`) for the whole limits screen. A VLW font only contains the glyphs listed when it was generated — add characters to the generator before using new ones.
- Display pins and the TFT_eSPI setup live in `platformio.ini` build flags, not in a `User_Setup.h`.

### Settings, phone protocol and updates

- `Settings cfg` (Wi-Fi, alerts token and region UID, weather coordinates, POSIX timezone, brightness, night schedule, auto-rotate) is loaded from NVS namespace `cfg` at boot; the macros in `wifi_config.h` are only the defaults for keys never saved. `applyConfig()` validates, stores and applies changes live, without a restart. The alerts task reads its part of `cfg` under the `lock` mutex.
- The phone speaks `key=value` lines (separated by `\n`) over two transports that share the same handlers (`configText()`, `statusText()`, `applyConfig()`, `runCommands()`):
  - **Wi-Fi, the normal one**: a `WebServer` on port 80, served from the main loop. `GET /status`, `GET`/`POST /config`, `POST /command`, `GET /scan`; every request needs the header `X-Key: <deviceKey>` (403 otherwise). `deviceKey` is 32 hex chars generated once and kept in NVS. The app finds the device after an address change by broadcasting `pcmon?` to UDP 4210; the device answers `pcmon=<name>`.
  - **Bluetooth, setup only** (NimBLE-Arduino 1.4.x): `startConfigMode()` / `stopConfigMode()` init and deinit the whole stack. Opened by a long press or automatically when no network is saved; closed by a short press, the `exit` command, or 5 minutes without a phone. One GATT service (UUIDs `7d2e000x-…` at the top of `main.cpp` and in `DeviceLink.kt`) with `config`, `command`, `status` (notify only prompts a full read) and `scan`; values are capped at 512 bytes. Only here does the config read include `key=`, which is how a phone gets it. NimBLE callbacks run on their own task and only stash the written text; `pollBle()` does the work.
- **Why Bluetooth is not always on**: with Bluetooth up the Wi-Fi driver insists on modem sleep (`WiFi.setSleep(false)` aborts — tested), and the radio duty-cycling pulls the 3.3 V rail enough to make the backlight flicker visibly. Lower TX power did not help. So normal operation is Wi-Fi only with `WiFi.setSleep(false)`, and the screen flickers during Bluetooth setup, which is accepted.
- Config keys: `ssid`, `pass`, `atok`, `auid`, `lat`, `lon`, `tz`, `bri`, `night`, `nfrom`, `nto`, `nbri`, `rot`; reads return `pass_set` / `atok_set` instead of the secrets. Commands: `screen=N`, `bri=N` (preview, not stored), `scan`, `reboot`, `exit`, `update=<sha256>,<url>`. Anything that would cut the reply short (reboot, update, joining another Wi-Fi network) is only flagged by the handler and carried out by `pollPending()`.
- **Brightness is software-only**: the backlight pin is not wired to a GPIO, so `setPalette()` scales every drawing colour (`kWhite`, `kCyan`, … are variables for that reason; never use `TFT_WHITE` directly) and `pollBrightness()` repaints the screen when the target changes (setting, preview, or the night schedule).
- **Firmware update** (`runUpdate()`): the device downloads `firmware.bin` itself over Wi-Fi into the spare OTA slot, with the alerts task paused to free RAM, then restarts (also on failure). Its TLS does not verify certificates, so the phone passes the image's SHA-256 (read from the GitHub API over verified TLS) and the device refuses an image that does not match; URLs outside `UPDATE_URL_PREFIX` are rejected.
- The button acts on release, so a short press can be told from the long one.

### Android app (`android/`)

Kotlin + Jetpack Compose, single activity, no networking or BLE libraries. `DeviceLink.kt` is the connection: an HTTP poll loop (once a second while the app is on screen) with UDP rediscovery for everyday use, and a GATT client with a one-at-a-time operation queue for setup; both expose the same Compose state and actions, so the UI does not care which is in use. `Updater.kt` reads the latest GitHub release, downloads and installs the app's own APK (FileProvider + system installer) and supplies the firmware URL and hash. UI (Ukrainian): `MainActivity.kt` (shell, Bluetooth scan / setup / searching screens), `Tabs.kt` (Керування / Налаштування / Пристрій), `Components.kt`, `Data.kt` (alert regions, timezones). minSdk 26; Bluetooth permissions are requested only for setup. Plain HTTP to the device is why the manifest allows cleartext traffic.

### Secrets

`firmware/src/wifi_config.h` is git-ignored and optional; it holds the factory defaults `WIFI_SSID`, `WIFI_PASSWORD`, `ALERTS_TOKEN`, `ALERTS_REGION_UID` (and optionally `WEATHER_LATITUDE` / `WEATHER_LONGITUDE`). `wifi_config.example.h` is the committed template; keep the two in step. Without it the device has no network until one is set from the app. Alerts are off while the token is empty. Values saved from the app live in NVS on the device and survive reflashing.

### External services

- **Weather**: open-meteo.com, no key, Kyiv coordinates by default.
- **Air raid alerts**: alerts.in.ua `/v2/iot/active_air_raid_alerts/{uid}.json`, which returns a one-letter status (`N`, `Y`, `P`, `R`). Docs: https://devs.alerts.in.ua/. The limit is 8–10 requests per minute per IP; the firmware polls every 20 s.
- **Claude limits** (in the agent's `LimitsReader`): `GET https://api.anthropic.com/api/oauth/usage`, the undocumented endpoint behind Claude Code's `/usage`. It is authorised with the access token from `~/.claude/.credentials.json`, which the agent only reads — it never refreshes or writes it. The token lasts about 8 hours and is renewed only when Claude Code is used in a terminal; once expired the limits show as unknown. The Fable limit is the `limits[]` entry with `kind: "weekly_scoped"` and `scope_key: "fable"`.
