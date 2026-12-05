# ZGW HMI — Android head-unit app

An Android Automotive app that plays the **infotainment side** of the zonal
gateway. It controls cabin climate and audio, and shows live what the QNX side
allowed and what it refused.

The app never touches CAN. It speaks the semantic text protocol of
[`zgw-hmi-bridge`](../docs/hmi-bridge.md) over TCP. Every frame on the vehicle
bus is built, range-checked and rate-limited on QNX. This matches how real
cockpits are built: Android runs in its own VM or on its own SoC, and reaches
the vehicle only through a narrow service owned by the safety side.

```
 Android emulator (AAOS 13)            Windows / WSL2 host                 QNX 8.0 VM
 ──────────────────────────            ───────────────────                 ──────────
 ZGW HMI app ──TCP 10.0.2.2:29540──►   bridge_forward.py ──TCP 29540──►   zgw-hmi-bridge ──► vcan1
             ◄── STATE json, 5 Hz ──   (plain byte pipe)                  (all checks here)
```

## Screen

The screen has three columns, each with one job.

| Column | Shows | Sends |
|---|---|---|
| **Cabin climate** | Dial: measured cabin temperature (arc) and target (tick). Fan level, A/C, recirculation, air mode, compressor power. | `HVAC temp=… fan=… ac=… recirc=… mode=…` |
| **Audio** | Requested volume, effective volume (speed-compensated by the audio ECU), source, mute. | `AUDIO vol=… mute=… comp=… src=…` |
| **Trust boundary** | Three layers: Android → `zgw-hmi-bridge` → comfort CAN. Each reply flashes **ACCEPTED** (green), **DENIED BY QNX** or **REJECTED** (red). Counters for accepted, denied and rate-limited commands, plus IDS HMI alerts and gateway safety latency. | Self-tests: **Send brake frame** (`RAW 100#FF…`, must be denied) and **Command burst** (30 commands, must be rate-limited). |

Design rules:

* The app shows vehicle data only when it is fresh. When the bridge reports a
  group as `null` (source silent for more than 500 ms), the app shows `--` and
  "HVAC ECU silent" / "audio ECU silent", and never an old value.
* A slider sends one command per gesture, on release. It does not send a stream
  while you drag.
* Touch targets are at least 44 dp high.
* The palette is dark. Blue marks the QNX/vehicle side, orange the comfort side.
  Green and red are used only for verdicts.

The top bar shows vehicle speed and the connection state. Tap the connection
chip to change the bridge address (stored in app preferences).

## Code

Plain Android framework with no AndroidX, Compose or other libraries. The APK
is about 2.4 MB.

| File | Contents |
|---|---|
| [`BridgeClient.kt`](app/src/main/java/dev/zgw/hmi/BridgeClient.kt) | Socket reader thread with reconnect back-off (0.5–4 s). A 3 s read timeout treats a silent link as dead. Writes go through a single-thread executor; callbacks arrive on the main thread. `VehicleState.parse` decodes a `STATE` line. |
| [`Views.kt`](app/src/main/java/dev/zgw/hmi/Views.kt) | Palette, card helpers, and the custom views `Chip`, `CabinDial`, `LevelBar` and `BoundaryView` (all Canvas-drawn). |
| [`MainActivity.kt`](app/src/main/java/dev/zgw/hmi/MainActivity.kt) | Layout, user actions, the reply log. |

The app targets compileSdk 34 and minSdk 29. It runs on phones and tablets too,
because the automotive feature is declared `required=false`.

## Build (Windows)

Requirements: JDK 17 and the Android SDK (platform 34, build-tools). Run in
**PowerShell**, from the `android/` folder:

```powershell
$env:JAVA_HOME = "C:\Android\jdk17\jdk-17.0.21.1+2"   # any JDK 17
$env:ANDROID_HOME = "C:\Android\Sdk"
.\gradlew.bat assembleDebug
# -> app\build\outputs\apk\debug\app-debug.apk
```

`local.properties` (git-ignored) holds `sdk.dir`. `gradle.properties` keeps the
build small (1 GB heap, no daemon), so it runs on a 16 GB machine with other work
open.

On Linux/WSL, use `./gradlew assembleDebug` with `ANDROID_HOME` set.

## Run in the emulator

One-time setup (PowerShell): install an Android Automotive image and create a
virtual device.

```powershell
sdkmanager "emulator" "system-images;android-33;android-automotive;x86_64"
avdmanager create avd -n zgw_aaos -k "system-images;android-33;android-automotive;x86_64" -d automotive_1024p_landscape
```

Each session needs three terminals.

1. **WSL terminal.** Make sure the QNX stack is running (`scripts/stack.sh start`), then start the forwarder:
   ```bash
   python3 host/hmi/bridge_forward.py
   ```
   Check it from Windows with `Test-NetConnection localhost -Port 29540`.
2. **PowerShell.** Start the emulator. These settings fit beside the QNX VM:
   ```powershell
   emulator -avd zgw_aaos -memory 1536 -no-snapshot -no-boot-anim
   ```
3. **PowerShell.** Install and start the app:
   ```powershell
   adb install -r app\build\outputs\apk\debug\app-debug.apk
   adb shell am start -n dev.zgw.hmi/.MainActivity
   ```

The connection dot turns green and the chip shows `QNX bridge · 10.0.2.2`. The dashboard
(`host/dashboard/server.py`) follows every change made in the app, because it
watches the same CAN frames.

### Troubleshooting

| Symptom | Check |
|---|---|
| `ENETUNREACH` / "Network is unreachable" | The emulator network is not up yet. Wait for boot to finish. Check `adb shell ip route`; if there is no default route, run `adb shell svc wifi enable` or cold-boot the AVD (`-no-snapshot`). |
| `ECONNREFUSED` | `bridge_forward.py` is not running, or WSL did not publish the port. Run `Test-NetConnection localhost -Port 29540` on Windows. |
| "cannot reach QNX bridge" in the forwarder log | The QNX VM or the bridge is down. Run `scripts/vm.sh status`, then `zgw-ctl services` on the target. |
| Connected but every field shows `--` / "ECU silent" | The vehicle simulator is not running. Start the dashboard or `host/replay/zgw_replay.py sim`. |
| Real device instead of the emulator | Set the chip address to the PC's LAN IP and allow port 29540 in the Windows firewall. |

Without the emulator, you can test the same protocol with the reference client
(`python3 host/hmi/zgw_hmi_client.py shell`).
