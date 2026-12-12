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

The app is one full-screen window, laid out like a production head unit:

* **Status bar** (top): gear P R N D, speed, the playing track, electric range,
  IDS state, QNX link, clock. The system bars are hidden, so this bar is ours.
* **Page** (middle).
* **Dock** (bottom, on every page): Home, Settings, Media, Security; cabin
  temperature −/+, fan (opens the climate panel), A/C, defrost; mute and
  volume −/+. Every dock control is a request to the HVAC or audio ECU through
  the bridge.

Nothing is stored in the app. Every switch and slider sends a request to an
ECU on QNX and moves only when that ECU reports the new state in `STATE`.

| Page | Shows | Sends |
|---|---|---|
| **Home** | The car in 3D on a night stage: an electric crossover modelled in code (no downloaded or OEM model) and drawn with OpenGL ES 2.0. Drag to turn it; it settles back after a few seconds. The daytime running lights follow the BCM, the sill light and floor glow take the drive-mode colour, and the pressures of the two wheels facing you sit under them. Frames are drawn only when something changes, so the 3D view costs the QNX VM nothing while idle. If OpenGL ES is missing, a flat drawing is shown instead. Gear and READY. Below: widgets for vehicle (battery, fuel, four tyre pressures), drive mode, now playing, and the QNX side (safety-path latency, IDS alerts, accepted/denied requests). | `DRIVE` |
| **Settings** | Categories on the left, one pane on the right. Each row shows which ECU owns the setting. **Drive**: Eco / Comfort / Sport, the VCU's answer and the **request path** (Android → bridge → gateway → VCU), green as far as the request got and red where it was refused. **Lighting**: automatic headlights, daytime running lights, welcome light, ambient level. **Locks**: live door-lock state from the BCM, lock when driving, mirror folding, child lock. **Battery**: charge and ranges from the VCU, read-only by design. **Sound**: speed-compensated volume, bass, treble. **Display**: screen brightness, which follows the BCM dimmer signal. | `DRIVE mode=…`, `BODY …`, `AUDIO comp=… bass=… treble=…` |
| **Climate panel** | Slides up over the current page above the dock; a tap outside closes it. Dial with the measured cabin temperature (arc) and target (tick), fan level, A/C, recirculation, air distribution, compressor power. | `HVAC fan=… ac=… recirc=… mode=…` |
| **Media** | Player with generated cover art, progress, controls and a library of six made-up tracks. The player runs in the audio ECU on QNX: play/pause, next/previous and the track choice are commands, and track and position come back from `AUDIO_Status`. No sound is produced, because the emulator runs without audio. Source and volume are also commands to the audio ECU, and the screen shows the speed-compensated amplifier level. | `MEDIA …`, `AUDIO vol=… src=…` |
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
| [`MainActivity.kt`](app/src/main/java/dev/zgw/hmi/MainActivity.kt) | Launcher shell: immersive full screen, page switching, forwards bridge events to the bars and pages. |
| [`Shell.kt`](app/src/main/java/dev/zgw/hmi/Shell.kt) | `StatusBar` and `Dock`. |
| [`Home.kt`](app/src/main/java/dev/zgw/hmi/Home.kt), [`Car3D.kt`](app/src/main/java/dev/zgw/hmi/Car3D.kt), [`Car.kt`](app/src/main/java/dev/zgw/hmi/Car.kt) | Home page; `Car3DView`, the procedural 3D car (lofted body, wheels, shaders, own EGL thread on a `TextureView`); `HeroCarView`, the flat fallback. |
| [`Settings.kt`](app/src/main/java/dev/zgw/hmi/Settings.kt) | Vehicle settings: drive, lighting, locks, battery, sound, display. |
| [`Pages.kt`](app/src/main/java/dev/zgw/hmi/Pages.kt) | Climate panel, Media and Security pages. |
| [`Controllers.kt`](app/src/main/java/dev/zgw/hmi/Controllers.kt) | `DriveController`, which follows one drive-mode request through bridge, gateway and VCU. `MediaModel`, which mirrors the player in the audio ECU. |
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
   emulator -avd zgw_aaos -memory 1536 -no-snapshot -no-boot-anim -writable-system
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

### One-time emulator setup: wide screen, no second display

The AAOS image opens a second "cluster" display next to the main one, and the
default screen is 1024×768. For one wide head-unit window:

1. In `%USERPROFILE%\.android\avd\zgw_aaos.avd\config.ini` set
   `hw.lcd.width = 1920`, `hw.lcd.height = 1200`, `hw.lcd.density = 240`.
2. Start the emulator with `-writable-system`, then clear the property that
   creates the cluster display:
   ```powershell
   adb root
   adb shell avbctl disable-verification
   adb remount
   adb reboot          # wait for boot
   adb root
   adb remount
   adb shell "sed -i 's/^hwservicemanager.external.displays=.*/hwservicemanager.external.displays=/' /product/etc/build.prop"
   adb reboot
   ```

The change lives in the AVD's writable overlay, so always start the emulator
with `-writable-system`. Without the flag the stock image (and its cluster
display) comes back.
