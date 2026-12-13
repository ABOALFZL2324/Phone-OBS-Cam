# Phone OBS Cam

[فارسی (Persian README)](README.fa.md)

Use one or multiple Android phones as ultra-low-latency native camera and microphone sources directly inside **OBS Studio** over your local Wi-Fi network — no external drivers, Node.js, or Python required on target PCs.

## Features

- **Native OBS Studio Plugin (`phone-obs-cam.dll`)**: Adds a dedicated **`Phone OBS Cam`** source under `Sources -> +` using `obs_source_set_async_unbuffered` and OBS clock sync for minimal latency.
- **Hardware-Accelerated Video & Per-Phone Audio**: Streams H.264 (Android `MediaCodec` with zero B-frames) decoded via Windows Media Foundation, plus `48 kHz` Mono PCM audio per source in OBS Audio Mixer.
- **Multi-Phone Support**: Connect multiple Android phones simultaneously with custom names (e.g., `Face Cam`, `Desk Cam`) and assign each to its own OBS Source.
- **Camera Standby / No Signal Screen**: Displays a clean `1280×720` **`CAMERA STANDBY`** card in OBS whenever a phone is disconnected or not yet connected.
- **LAN Auto-Discovery**: Uses UDP broadcast (`8767`) so the Android app automatically detects your OBS PC on the same Wi-Fi (manual `IP:Port` and QR scan are also supported).
- **Android App (DroidCam-Style + Fullscreen Camera)**:
  - Camera and microphone stay **off** until connected.
  - Switches automatically to **16:9 Fullscreen Landscape** camera mode upon connection with transparent corner controls.
  - Supports **Pinch-to-Zoom**, on-screen zoom slider, **Tap-to-Focus**, flashlight (torch), front/back camera switch, resolution toggle (`480p` / `720p` / `1080p`), power-saving dim screen, and instant **Persian / English** language toggle.
- **OBS Controls, Quick Dock & Hotkeys**:
  - Grouped bilingual **Properties** inside OBS: phone selector + refresh, resolution, FPS (`24` / `30` / `60`), horizontal mirror, zoom slider (`1.0x–4.0x`), exposure slider (`-4` to `+4`), zoom in/out buttons, flash, focus, mic, dim screen, and dock guide.
  - **OBS Custom Browser Dock**: Add `http://127.0.0.1:8765/dock` under `Docks -> Custom Browser Docks...` for one-click controls right inside the OBS main window.
  - **OBS Hotkeys**: Bind keyboard shortcuts under `Settings -> Hotkeys` (`Zoom In`, `Zoom Out`, `Toggle Flash`, `Auto Focus`, `Switch Camera`, `Toggle Microphone`, `Toggle Dim Screen`).
  - **Web Control Panel**: Full live dashboard at `http://127.0.0.1:8765` synced in real time with each phone's actual state.

## Quick Start

### 1. Install on Windows (OBS PC)
1. Download and run [`dist/PhoneOBSCam-Setup.exe`](dist/PhoneOBSCam-Setup.exe).
2. The installer automatically detects OBS Studio, installs `phone-obs-cam.dll`, places a copy of `PhoneOBSCam.apk`, and adds Windows Firewall rules for TCP `8765`, `8766` and UDP `8767`.

### 2. Install on Android
1. Install [`dist/PhoneOBSCam.apk`](dist/PhoneOBSCam.apk) on your Android phone (Android 7.0+ / API 24+).
2. Connect your phone and PC to the same Wi-Fi network.
3. Open **Phone OBS Cam**, set a custom camera name, wait for auto-discovery (or enter `PC_IP:8766`), and tap **Start & Connect to OBS**.

### 3. Add to OBS Studio
1. Open **OBS Studio**.
2. In **Sources**, click **`+`** and select **`Phone OBS Cam`**.
3. Select your phone under **Phone Device** (or leave on `Auto`). Repeat to add multiple phones in the same Scene.
4. *(Optional)* Add a quick toolbar dock via **`Docks -> Custom Browser Docks...`** pointing to `http://127.0.0.1:8765/dock`.

## Project Structure

- `obs-plugin/` — C++17 native OBS plugin (`src/plugin-main.cpp`, `src/phone-hub.cpp`, `src/h264-decoder.cpp`) and Inno Setup script (`installer.iss`)
- `android-app/` — Kotlin Android app using Camera2, MediaCodec H.264, and AudioRecord
- `dist/` — Pre-built Windows installer (`PhoneOBSCam-Setup.exe`) and Android APK (`PhoneOBSCam.apk`)

## Building from Source

### OBS Plugin (Windows x64)
Requirements: Visual Studio 2022 Build Tools (MSVC + Windows SDK), CMake, Inno Setup 6, and `libobs` headers + `obs.lib` placed in `obs-plugin/deps/obs-sdk/`.

```powershell
cmake -S obs-plugin -B obs-plugin/build -G "Visual Studio 17 2022" -A x64
cmake --build obs-plugin/build --config Release
```

### Android App
Open `android-app/` in Android Studio or build via Gradle:

```powershell
cd android-app
.\gradlew.bat assembleDebug
```

## Author

Created by [mehraani.ir](https://www.mehraani.ir)

## License

Licensed under the [GNU General Public License v3.0](LICENSE).
