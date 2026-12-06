# ZGW HMI — Android head-unit launcher

An Android Automotive launcher that plays the **infotainment side** of the
zonal gateway. It replaces the system home screen and system bars, controls
climate and audio, requests the drive mode, and shows live what the QNX side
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

## Screens

A navigation rail on the left switches between five pages. The status bar at
the top (speed, clock, QNX connection) belongs to the app, because the system
bars are hidden.

| Page | Shows | Sends |
|---|---|---|
| **Home** | Gear and READY. A top view of the car with the four tyre pressures (amber below 1.9 bar), coloured by the drive mode. Battery and fuel range. Quick drive-mode, climate and now-playing cards. A "QNX vehicle side" card with safety-path latency, IDS alerts and this app's accepted/denied requests. | `DRIVE`, `HVAC temp=…` |
| **Drive** | Eco / Comfort / Sport cards. The VCU's answer ("Sport accepted by the VCU", "Refused by the VCU: vehicle not READY", …). A **request path** (Android → bridge → gateway → VCU) that lights up green as far as the request got, and red at the stage that refused it. | `DRIVE mode=eco\|comfort\|sport` |
| **Climate** | Dial with the measured cabin temperature (arc) and target (tick). Fan level, A/C, recirculation, air distribution, compressor power. | `HVAC temp=… fan=… ac=… recirc=… mode=…` |
| **Media** | Demo player: generated cover art, progress, controls and a library of six made-up tracks. Playback is simulated, because the emulator runs without audio. Source and volume are real commands to the audio ECU, and the screen shows the speed-compensated amplifier level. | `AUDIO vol=… src=…` |
| **Security** | Trust-boundary view that flashes **ACCEPTED** / **DENIED BY QNX** / **REJECTED** for every reply. Counters, safety latency, IDS alerts. Self-tests: **Send brake frame** (must be denied) and **Command burst** (must be rate-limited). Reply log. | `RAW 100#FF…`, 30 × `AUDIO` |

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
| [`MainActivity.kt`](app/src/main/java/dev/zgw/hmi/MainActivity.kt) | Launcher shell: navigation rail, status bar, immersive full screen, forwards bridge events to the pages. |
| [`Pages.kt`](app/src/main/java/dev/zgw/hmi/Pages.kt) | The five pages (Home, Drive, Climate, Media, Security). |
| [`Controllers.kt`](app/src/main/java/dev/zgw/hmi/Controllers.kt) | `DriveController`, which follows one drive-mode request through bridge, gateway and VCU. `MediaModel`, the simulated player. |
| [`Views.kt`](app/src/main/java/dev/zgw/hmi/Views.kt), [`Widgets.kt`](app/src/main/java/dev/zgw/hmi/Widgets.kt), [`Icons.kt`](app/src/main/java/dev/zgw/hmi/Icons.kt) | Palette and Canvas-drawn views: `Chip`, `CabinDial`, `LevelBar`, `BoundaryView`, `CarTopView`, `ModeCard`, `RequestPathView`, `CoverView`, and line icons (own artwork). |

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

Each session needs three terminals. When a real device is also connected, add `-s emulator-5554` to every `adb` command.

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
4. Optional: make it the home screen, so the head unit boots into it:
   ```powershell
   adb shell cmd role add-role-holder --user 10 android.app.role.HOME dev.zgw.hmi
   ```
   (`--user 10` is the driver profile on the AAOS emulator.) To undo it, use
   `adb shell cmd role remove-role-holder --user 10 android.app.role.HOME dev.zgw.hmi`.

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
