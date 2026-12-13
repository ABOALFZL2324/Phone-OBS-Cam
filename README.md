# Phone OBS Cam

[فارسی (Persian README)](README.fa.md)

Use one or multiple Android phones as native low-latency camera and microphone sources directly inside **OBS Studio** over your local Wi-Fi network — no external driver or Node.js required on target PCs.

## Features

- **Native OBS Studio Plugin (`phone-obs-cam.dll`)**: Adds a dedicated **`Phone OBS Cam`** source under `Sources -> +`.
- **Multi-Phone Support**: Connect multiple Android phones simultaneously, each with a custom name (e.g., `Face Cam`, `Desk Cam`) and its own Scene source.
- **Per-Phone Audio Channels**: Each phone outputs both video (hardware-decoded H.264 via Windows Media Foundation) and 48 kHz PCM audio directly into OBS Audio Mixer.
- **Auto-Discovery on LAN**: Uses UDP broadcast (`8767`) so the Android app automatically finds your OBS PC on the same Wi-Fi.
- **Remote Controls**: Switch front/back camera, resolution (`480p` / `720p` / `1080p`), frame rate (`24` / `30` / `60 fps`), flashlight (torch), microphone mute, auto-focus, and power-saving dim screen mode directly from OBS Source Properties or the built-in web panel (`http://127.0.0.1:8765`).
- **One-Click Windows Installer**: Distribute `dist/PhoneOBSCam-Setup.exe` to any Windows 10/11 (64-bit) PC with OBS Studio.

## Quick Start

### 1. Install on Windows (OBS PC)
1. Download and run [`dist/PhoneOBSCam-Setup.exe`](dist/PhoneOBSCam-Setup.exe).
2. It automatically detects your OBS Studio installation directory, installs the plugin, places a copy of the Android APK, and configures Windows Firewall rules (TCP `8765`, `8766` and UDP `8767`).

### 2. Install on Android
1. Install [`dist/PhoneOBSCam.apk`](dist/PhoneOBSCam.apk) on your Android phone (Android 7.0+ / API 24+).
2. Connect your phone and PC to the same Wi-Fi network.
3. Open **Phone OBS Cam**, enter a custom name for your phone, wait for auto-discovery (or enter your PC IP), and tap **Connect to OBS**.

### 3. Add to OBS Studio
1. Open **OBS Studio**.
2. In **Sources**, click **`+`** and select **`Phone OBS Cam`**.
3. Open Properties and select your phone from **Phone Device** (or leave on `Auto`).
4. Repeat to add as many phones as you want in the same Scene.

## Project Structure

- `obs-plugin/` — C++17 native OBS plugin (`phone-obs-cam.dll`) + Inno Setup script (`installer.iss`)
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
