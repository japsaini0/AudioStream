# AudioStream

A lightweight native Windows (Win32 / WASAPI) C++17 application that captures system audio and streams it simultaneously to multiple connected audio and Bluetooth output devices, with per-device volume, mute, and delay compensation.

## Features

- **Multi-device simultaneous audio streaming**: Captures system audio once into a lock-free/shared ring buffer (`48 kHz`, stereo) and renders it concurrently to all enabled output devices.
- **WASAPI Process Loopback capture**: Uses Windows Process Loopback capture (with automatic fallback to Endpoint Loopback) so AudioStream's own output is excluded from capture to prevent feedback loops.
- **Bluetooth auto-connect & device management**: Periodically scans paired Bluetooth audio sink devices (every 12 seconds) and automatically connects non-excluded devices when **Auto Mode** is enabled.
- **Per-device controls**:
  - Enable / disable streaming per device
  - Exclude specific devices from auto-connect
  - Mute toggle
  - Independent volume slider (`0%` – `100%`)
  - Delay compensation slider (`0` – `500 ms`) for synchronizing multiple speakers/headphones
- **System tray & startup integration**:
  - Single-instance enforcement (re-launching focuses the existing window)
  - Minimize to system tray (`Hide to Tray`) and `--minimized` command-line flag
  - Optional **Launch at Startup** (adds a `"<path-to-AudioStream.exe>" --minimized` entry under `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`)
- **Persistent settings**: Automatically saves preferences and per-device settings to `%APPDATA%\AudioStream\config.json`.

## Requirements

- **OS**: Windows 10 or Windows 11 (targets Windows 10 SDK `0x0A00000B`)
- **Build tools**:
  - [CMake](https://cmake.org/) `3.20` or later
  - One of the following C++17 toolchains:
    - **MinGW-w64 (UCRT64)** with `Ninja` (e.g., via MSYS2), or
    - **Visual Studio 2022** (Desktop development with C++ / MSVC x64)

## Building from Source

Clone the repository first:

```powershell
git clone https://github.com/japsaini0/AudioStream.git
cd AudioStream
```

### Option 1: MinGW-w64 UCRT64 + Ninja (CMake Preset)

Make sure `g++`, `cmake`, and `ninja` from your MinGW-w64 UCRT64 toolchain are in `PATH`, then run:

```powershell
cmake --preset mingw-ucrt64
cmake --build --preset mingw-ucrt64
```

Output binaries are created in `build-mingw/`:
- `build-mingw\AudioStream.exe`
- `build-mingw\AudioStreamTests.exe`

### Option 2: Visual Studio 2022 x64 (CMake Preset)

```powershell
cmake --preset vs2022-x64
cmake --build --preset vs2022-x64-release
```

Output binaries are created in `build-vs\Release/`:
- `build-vs\Release\AudioStream.exe`
- `build-vs\Release\AudioStreamTests.exe`

## Running Tests

After building, run the unit and smoke tests via CTest:

**MinGW-w64:**
```powershell
ctest --test-dir build-mingw --output-on-failure
```

**Visual Studio 2022:**
```powershell
ctest --test-dir build-vs -C Release --output-on-failure
```

## Usage

1. Launch `AudioStream.exe` (pass `--minimized` to start directly in the system tray).
2. Connect or pair your Bluetooth headphones/speakers or wired audio endpoints in Windows.
3. Click **Refresh** if needed to rescan devices, or leave **Auto Mode** checked for automatic Bluetooth connection and streaming.
4. For each listed device, adjust:
   - **Enable** checkbox to include/exclude it from active streaming
   - **Exclude** checkbox to stop Auto Mode from auto-connecting that Bluetooth device
   - **Mute** button and **Volume** slider
   - **Delay (ms)** slider (`0–500 ms`) to align audio timing across multiple outputs
5. Use **Start** / **Stop** to manually control streaming, or **Hide to Tray** to keep AudioStream running in the background.

## Configuration

Settings are stored in JSON format at:

```text
%APPDATA%\AudioStream\config.json
```

Tracked options include `autoMode`, `launchAtStartup`, `minimizeToTray`, and per-device `enabled`, `excluded`, `muted`, `volume`, and `delayMs` values.

## Project Structure

```text
AudioStream/
├── CMakeLists.txt           # CMake build & CTest configuration
├── CMakePresets.json        # Presets for VS 2022 x64 and MinGW-w64 UCRT64
├── app.manifest             # Windows application manifest (MSVC)
├── src/
│   ├── main.cpp             # Entry point, DPI awareness, single-instance guard
│   ├── AppController.*      # Coordinates capture, rendering, device state, and config
│   ├── AudioCapture.*       # WASAPI process/endpoint loopback capture
│   ├── AudioRenderer.*      # Per-device WASAPI audio rendering with volume/delay
│   ├── AudioConverter.*     # Audio format conversion helpers
│   ├── AudioTypes.h         # Shared constants, enums, and state/config structs
│   ├── AutoConnectManager.* # Periodic Bluetooth audio sink discovery & auto-connect
│   ├── ConfigStore.*        # JSON config persistence and Windows startup registry entry
│   ├── DeviceManager.*      # Windows audio endpoint enumeration
│   ├── RingBuffer.*         # Shared audio ring buffer
│   ├── UI.*                 # Native Win32 GUI & system tray integration
│   ├── ComHelpers.h         # RAII wrappers for COM / Win32 handles
│   └── Guids.cpp            # Windows audio/property GUID definitions
└── tests/
    └── test_main.cpp        # Unit and smoke tests (`AudioStreamTests`)
```
