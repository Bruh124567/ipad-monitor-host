# iPad Monitor Host

Windows host software and virtual display driver for turning an iPad into a wired external monitor over USB.

> **Current project status** — `ipad_host` requires a working `IpadMonitorIdd` adapter and `vdctl.exe` before it starts USB discovery. The host still streams a test pattern, so you can run it without creating a virtual monitor. Desktop capture and hardware video encoding are planned.

---

## Table of Contents

- [Repository Structure](#repository-structure)
- [Host startup and Windows tests](docs/host-startup.md)
- [Windows CI/CD with GitHub Actions](docs/ci-cd.md)
- [Build & Setup Guide](#build--setup-guide)
  - [Run a GitHub Actions build](#run-a-github-actions-build)
  - [Prerequisites](#prerequisites)
  - [1. Build `ipad_host` (USB Link & Test Streamer)](#1-build-ipad_host-usb-link--test-streamer)
  - [2. Build `IpadMonitorIdd` (Virtual Display Driver)](#2-build-ipadmonitoridd-virtual-display-driver)
  - [3. Build `vdctl` (Driver Control CLI)](#3-build-vdctl-driver-control-cli)
  - [4. Sign, Install & Test the Virtual Monitor](#4-sign-install--test-the-virtual-monitor)
- [How It Works (In Detail)](#how-it-works-in-detail)
  - [High-Level Architecture](#high-level-architecture)
  - [Part 1: USB Discovery & Tunneling (`usbmuxd`)](#part-1-usb-discovery--tunneling-usbmuxd)
  - [Part 2: Binary Wire Protocol & Session Lifecycle](#part-2-binary-wire-protocol--session-lifecycle)
  - [Part 3: Virtual Display Driver (`IddCx`)](#part-3-virtual-display-driver-iddcx)
  - [Part 4: Driver Management & IOCTL Control (`vdctl`)](#part-4-driver-management--ioctl-control-vdctl)
- [Known Limitations](#known-limitations)
- [License](#license)

---

## Repository Structure

```text
ipad-monitor-host/
├── CMakeLists.txt               # Builds ipad_host.exe (C++17, Winsock2, WinMM, SetupAPI, Shell32)
├── DRIVER.md                    # Quick-start guide specifically for the virtual display driver
├── LICENSE                      # GNU GPL v3
├── common/
│   └── ipad_idd_ioctl.h         # Shared device interface GUID, IOCTL codes, and ABI structs
├── docs/
│   ├── ci-cd.md                 # GitHub Actions, Windows test builds and troubleshooting
│   ├── host-startup.md          # Startup behavior, Windows tests and troubleshooting
│   └── plan/                    # Implementation plans
├── src/
│   ├── main.cpp                 # Single-instance guard, Session, test-pattern renderer, CLI loop
│   ├── startup.h / startup.cpp  # Driver detection, vdctl status checks and interactive setup
│   ├── startup_internal.h       # Startup operations and deadlines shared with tests
│   ├── protocol.h               # Binary wire framing, Reader/Writer, message structs
│   ├── net.h                    # Winsock sendAll/recvAll helpers and TCP_NODELAY
│   ├── usbmux.h / usbmux.cpp    # Apple Mobile Device Service (usbmuxd) device watcher & tunnel
│   └── plist.h                  # Minimal XML plist key/value parser for usbmuxd messages
├── tests/
│   └── startup_tests.cpp        # Startup unit tests and Windows child-process test
├── driver/
│   ├── IpadMonitorIdd.vcxproj   # MSBuild project targeting UMDF 2.31 + IddCx 1.4 (x64)
│   ├── IpadMonitorIdd.inf       # INF configuring IndirectKmd upper filter & WUDFRd reflector
│   ├── package-and-sign.ps1     # Creates local test cert, Inf2Cat catalog, and signs driver package
│   ├── install-from-host.ps1    # Runs signing and vdctl install in one elevated process
│   └── src/
│       ├── Driver.h / Driver.cpp# WDF/IddCx callbacks, D3D11 device, SwapChainProcessor, IOCTLs
│       └── Edid.h               # Dynamic 128-byte EDID 1.4 block generator
└── tools/
    └── vdctl/
        ├── CMakeLists.txt       # Builds vdctl.exe (C++17, SetupAPI, NewDev)
        └── vdctl.cpp            # Driver install/uninstall/restart and monitor add/remove/status CLI
```

---

## Build & Setup Guide

### Run a GitHub Actions build

1. In GitHub, open **Actions → Windows build and tests** and select a successful push or manual run for a commit you trust.
2. Under **Artifacts**, download **ipad-monitor-windows-x64-release**. Extract the entire ZIP into a new folder on the Windows x64 test PC. Keep the directory structure intact so the host can find `vdctl.exe` and the driver setup files.
3. If the adapter is already installed, you can skip the build and signing tools. For a first installation, follow [DRIVER.md, section 0](DRIVER.md#0-one-time-setup-administrator-powershell). The ZIP includes the unsigned driver DLL, INF and setup scripts. Local test signing still requires the SDK and WDK tools.
4. Open regular PowerShell in the extracted folder and run the host. See [Start the host](#start-the-host) for the install prompt and [Prerequisites](#prerequisites) for the Apple service and iPad app.

```powershell
.\build\Release\ipad_host.exe --width 480 --height 270 --fps 30
```

The [Windows workflow](.github/workflows/windows.yml) builds x64 Release on pushes, pull requests and manual runs. It runs [all five startup tests](docs/host-startup.md#what-the-tests-cover), then launches the staged host and chooses **Q** at the setup prompt. CI never signs or installs the driver. Successful pushes and manual runs publish the ZIP for 30 days. The [CI/CD guide](docs/ci-cd.md) explains how to verify the ZIP, reproduce the build and diagnose failures.

### Prerequisites

- **OS:** Windows 10 (version 2004 / build 19041 or newer) or Windows 11, **x64**.
- **Toolchain:**
  - **Visual Studio 2026** with the **Desktop development with C++** workload and **CMake 4.2 or newer** for the [Visual Studio 2026 generator](https://cmake.org/cmake/help/latest/generator/Visual%20Studio%2018%202026.html) used below. The CMake projects declare a minimum of 3.20. Other toolchains, such as VS 2022, need a matching generator and toolset.
  - **Windows Driver Kit (WDK)** and matching **Windows SDK** (required only for building and packaging `IpadMonitorIdd`).
- **For testing the driver locally (Administrator PowerShell):**
  - Disable Secure Boot in firmware/BIOS if enabled, enable test-signed drivers, and reboot:
    ```powershell
    bcdedit /set testsigning on
    ```
- **For running `ipad_host` against an iPad:**
  - Install **iTunes** or the **Apple Devices** app so **Apple Mobile Device Service** (`usbmuxd` on `127.0.0.1:27015`) is running.
  - Have the companion iPad Monitor app open and listening on TCP port `7878`.

---

### 1. Build `ipad_host` (USB Link & Test Streamer)

You can [run the startup tests](docs/host-startup.md#run-the-tests-on-windows) before installing the driver or connecting an iPad.

From the repository root:

```powershell
cmake -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
```

Keep the executable in `build\<configuration>\` or `build\` for a single-configuration generator such as Ninja. The host locates the repository from its executable path, so you can launch it from another working directory. Complete steps 2 and 3 before the first run. If the driver is already installed, you can skip step 2.

---

### 2. Build `IpadMonitorIdd` (Virtual Display Driver)

From a **Developer PowerShell for Visual Studio** (or by opening `driver\IpadMonitorIdd.vcxproj` in Visual Studio and building `Release | x64`):

```powershell
msbuild driver\IpadMonitorIdd.vcxproj /p:Configuration=Release /p:Platform=x64
```

This outputs `driver\build\x64\Release\IpadMonitorIdd.dll`.

> **Note on SDK/WDK paths:** The project file explicitly appends `Windows Kits\10\Include\<WindowsTargetPlatformVersion>\um\iddcx\1.4` and links against `iddcxstub.lib` from the matching `Lib` folder because the default UMDF toolset does not automatically add versioned IddCx subdirectories.

---

### 3. Build `vdctl` (Driver Control CLI)

```powershell
cmake -S tools\vdctl -B tools\vdctl\build -G "Visual Studio 18 2026" -A x64
cmake --build tools\vdctl\build --config Release
```

> **Note:** If `tools\vdctl\build\` contains a `CMakeCache.txt` generated on another machine or at another path, move the old build directory aside before configuring.

The host uses the first `vdctl.exe` it finds under `tools\vdctl\build\`. It checks `Release\`, `RelWithDebInfo\`, `Debug\`, `MinSizeRel\` and finally the build directory itself. A build outside `Release\` produces a warning and startup continues. If the selected file is corrupt, inaccessible or gives an unrecognized status response, fix or rebuild that copy before trying again.

---

### 4. Sign, Install & Test the Virtual Monitor

#### Start the host

After configuring test signing, run the host from a regular PowerShell window. All three stream settings are optional.

```powershell
.\build\Release\ipad_host.exe --width 480 --height 270 --fps 30
```

If Windows has no `Root\IpadMonitorIdd` device and `vdctl` passes validation, enter **I** to install or **Q** to quit. Install checks for the Release x64 driver DLL, INF and setup scripts before requesting UAC approval. The elevated helper runs `driver\package-and-sign.ps1` and then the selected `vdctl.exe install` with `driver\package\IpadMonitorIdd.inf`. The signing script may create a test certificate and trust it in the computer's **Trusted Root Certification Authorities** and **Trusted Publishers** stores. Only approve setup from a checkout you trust.

The original host checks `vdctl status` at every startup and after installation. USB discovery starts as soon as the command succeeds with `adapter ready: yes`. `virtual monitor: none` is valid. The host retries transient failures once a second for up to 10 seconds, with a maximum of 3 seconds per command. If the adapter stays unavailable, run `vdctl restart` as administrator and then `vdctl status`. The status command works with or without elevation. See [DRIVER.md, sections 0–2](DRIVER.md) for recovery steps.

Width and height each accept `64..4096`, and fps accepts `1..120`. While streaming, use `t` for Touch, `a` for Audio, `o` for Overlay and `q` to quit.

#### Manual installation and optional monitor controls

To install manually, run steps 1 and 2 below from **Administrator PowerShell** at the repository root. Skip them if the host installed the driver. Step 3 lets you try a virtual monitor. Uninstalling in step 4 removes a host prerequisite.

1. **Package and test-sign the driver:**
   ```powershell
   .\driver\package-and-sign.ps1
   ```
   This locates the latest `Inf2Cat.exe` and `signtool.exe` in Windows Kits 10, creates (or reuses) a self-signed code-signing certificate named `CN=iPadMonitorTestCert` in `LocalMachine\My`, trusts it in `LocalMachine\Root` and `LocalMachine\TrustedPublisher`, signs `IpadMonitorIdd.dll`, builds `IpadMonitorIdd.cat` targeting `10_x64`, and signs the catalog inside `driver\package\`.

2. **Install the driver and check readiness:**
   ```powershell
   .\tools\vdctl\build\Release\vdctl.exe install .\driver\package\IpadMonitorIdd.inf
   .\tools\vdctl\build\Release\vdctl.exe status
   ```
   Expected output: `adapter ready: yes` and `virtual monitor: none`. Device Manager will show **iPad Monitor Virtual Display** under **Display adapters**.

3. **Create and remove a virtual monitor:**
   ```powershell
   .\tools\vdctl\build\Release\vdctl.exe add 1920 1080
   # Or specify custom resolution & refresh rate (320..7680 x 240..4320 @ 24..144 Hz):
   .\tools\vdctl\build\Release\vdctl.exe remove
   .\tools\vdctl\build\Release\vdctl.exe add 2732 2048 60
   ```
   The monitor appears in **Settings > System > Display**, where you can extend the desktop onto it or adjust scaling.

4. **Uninstall when finished:**
   ```powershell
   .\tools\vdctl\build\Release\vdctl.exe uninstall
   ```
   `uninstall` removes the `Root\IpadMonitorIdd` device instance. To also purge the driver package from the Windows Driver Store, run `pnputil /enum-drivers` and then `pnputil /delete-driver oemNN.inf /uninstall`.

---

## How It Works (In Detail)

### High-Level Architecture

The host uses `vdctl` to check the driver before opening the USB link.

```mermaid
flowchart LR
    subgraph UserSpace["Windows User Space"]
        Host["ipad_host.exe"]
        AppleSvc["AppleMobileDeviceService (127.0.0.1:27015)"]
        Vdctl["vdctl.exe"]
        Driver["WUDFHost.exe (IpadMonitorIdd.dll)"]
    end

    subgraph Kernel["Windows Kernel & GPU"]
        Wdf["WUDFRd.sys / IndirectKmd"]
        Dwm["Windows DWM / DXGI / GPU"]
    end

    subgraph Device["iPad (USB)"]
        App["iPad Monitor App (TCP :7878)"]
    end

    Host <-->|"usbmuxd plist + raw TCP tunnel"| AppleSvc
    Host -->|"status / optional setup"| Vdctl
    AppleSvc <-->|"USB Lightning / USB-C"| App
    Vdctl -->|"IOCTL_IPADMON_*"| Wdf
    Wdf <-->|"UMDF / IddCx 1.4"| Driver
    Driver <-->|"D3D11 SwapChain"| Dwm
```

1. **USB Transport & Test Streamer (`src/`):** Finds attached iPads via Apple's local USB multiplexer daemon, tunnels a TCP socket straight to port `7878` on the iPad, negotiates session capabilities, streams raw BGRA test frames, and collects latency/battery telemetry.
2. **Virtual Display Driver & CLI (`driver/`, `common/`, `tools/vdctl/`):** Exposes a software display adapter to Windows via Microsoft's **Indirect Display Driver (IddCx)** framework, dynamically synthesizes an EDID and mode list on IOCTL demand, and runs a GPU D3D11 swap-chain consumer thread.

---

### Part 1: USB Discovery & Tunneling (`usbmuxd`)

On Windows, iTunes and the Apple Devices app install **Apple Mobile Device Service**, which acts as a local USB multiplexer (`usbmuxd`) listening on **`127.0.0.1:27015`**. Rather than using `libimobiledevice` or raw Apple USB drivers directly, `src/usbmux.cpp` speaks the `usbmuxd` binary-plus-plist protocol directly over Winsock2.

#### `usbmuxd` Wire Framing
Every request and response sent to/from `127.0.0.1:27015` begins with a 16-byte header (`uint32_t[4]`, little-endian):

| Offset | Type | Value | Meaning |
| :--- | :--- | :--- | :--- |
| `0..3` | `uint32_t` | `16 + xml.size()` | Total packet length including header |
| `4..7` | `uint32_t` | `1` | Protocol version (`1` = plist protocol) |
| `8..11` | `uint32_t` | `8` | Packet type (`8` = plist message) |
| `12..15` | `uint32_t` | `tag` | Request correlation tag (`1` for Listen, `2` for Connect) |

The body is a UTF-8 Apple XML Property List containing standard client identifiers (`BundleID`, `ClientVersionString`, `ProgName`, `kLibUSBMuxVersion = 3`) plus `MessageType` and request-specific fields. Responses are parsed by `src/plist.h`, a zero-dependency scanner (`valueAfterKey`) that extracts `<string>` and `<integer>` values immediately following `<key>...</key>`.

#### How `DeviceWatcher` Finds USB iPads
1. `DeviceWatcher::start()` spawns a background thread running `DeviceWatcher::run()`.
2. It connects to `127.0.0.1:27015` (setting `TCP_NODELAY`) and sends `MessageType = Listen`.
3. Once `usbmuxd` replies with `<key>Number</key><integer>0</integer>`, the socket stays open and receives asynchronous event plists:
   - **`Attached`**: Checks `<key>ConnectionType</key>` and ignores anything other than `"USB"` (filtering out Wi-Fi sync devices). Extracts `DeviceID` and appends it to `ids_` under `mu_`.
   - **`Detached`**: Removes the matching `DeviceID` from `ids_`.
4. If `AppleMobileDeviceService` is down or disconnects, `DeviceWatcher` logs a one-time notice, clears `ids_`, and retries every 1–2 seconds.

#### How `usbmuxConnect` Opens the TCP Tunnel
The main loop in `src/main.cpp` polls `watcher.devices()` once per second. For each attached `DeviceID`, `usbmuxConnect(deviceId, 7878, &result)`:
1. Opens a **separate** TCP connection to `127.0.0.1:27015`.
2. Sends `MessageType = Connect` with:
   - `DeviceID` (`<integer>`)
   - `PortNumber` (`<integer>` with `htons(7878)` — `usbmuxd` requires the port in **network byte order**, so `7878` / `0x1EC6` becomes `50718` / `0xC61E`)
3. Reads the reply plist and checks `Number`:
   - `0`: Success. From this moment on, `usbmuxd` turns that socket into a **transparent raw TCP pipe** directly to TCP port `7878` on the iPad.
   - `2`: Unknown device ID.
   - `3`: Connection refused (the iPad app is not open/listening on port `7878`).
   - `-1`: `AppleMobileDeviceService` unreachable.

---

### Part 2: Binary Wire Protocol & Session Lifecycle

Once `usbmuxConnect` returns a connected socket, `ipad_host.exe` hands ownership to a `Session` object (`src/main.cpp`) using the framing defined in `src/protocol.h`.

#### Single-Instance Lock & Timing
At startup, `main()` acquires a named Win32 mutex (`Local\ipad-monitor-host` via `CreateMutexW`). If `ERROR_ALREADY_EXISTS` is returned, it alerts the user and exits so two host processes cannot fight over the same USB link. It also calls `timeBeginPeriod(1)` to drop Windows' default ~15.6 ms sleep granularity down to ~1 ms for frame pacing.

#### Frame Format (`proto::kHeaderSize = 20`)
Every message in either direction is prefixed with a 20-byte little-endian header:

| Offset | Size | Field | Description |
| :--- | :--- | :--- | :--- |
| `0` | 4 (`u32`) | `magic` | `0x4E4D5049` (bytes `49 50 4D 4E`, ASCII `"IPMN"`) |
| `4` | 1 (`u8`) | `version` | Protocol version (`1`) |
| `5` | 1 (`u8`) | `channel` | `0` Control, `1` Video, `2` Audio, `3` Touch, `4` Telemetry |
| `6` | 2 (`u16`) | `type` | Channel-specific message ID |
| `8` | 4 (`u32`) | `length` | Payload size in bytes (validated `<= 64 MiB`) |
| `12` | 8 (`u64`) | `ptsUs` | Microsecond timestamp relative to stream start (`t0`) |

#### Handshake, Streaming & Control Flow

```mermaid
sequenceDiagram
    participant PC as ipad_host.exe (PC)
    participant iPad as iPad Monitor App (TCP :7878)

    Note over PC,iPad: usbmuxd Connect succeeded -> raw TCP tunnel
    iPad->>PC: Control / kHello (version, screen w/h, max fps, prefs flags)
    PC->>PC: Validate version == 1, compute effectiveFlags = iPad & PC
    PC->>iPad: Control / kHelloAck (stream w/h, stream fps, effectiveFlags)

    par Sender Thread (senderLoop)
        loop Every 1/fps seconds
            PC->>iPad: Video / kFrameRawBgra (12B w/h/stride + BGRA pixels)
        end
        loop Every > 2 seconds
            PC->>iPad: Control / kPing (u64 nowUs)
        end
    and Receiver Loop (Session::run)
        iPad-->>PC: Control / kPong (echoed u64 timestamp -> RTT ms)
        iPad-->>PC: Telemetry / kDeviceStatus (battery %, charging, drawn fps)
        iPad->>PC: Control / kSettingsUpdate (features the iPad wants on)
        PC->>iPad: Control / kSettingsUpdate (new effectiveFlags)
    and Keyboard Thread (keyLoop)
        PC->>iPad: Control / kSettingsUpdate (new effectiveFlags on t/a/o key)
    end
```

1. **Handshake (`kHello` / `kHelloAck`):**
   - `Session::run()` sets a `5000 ms` `SO_RCVTIMEO` and waits for the iPad to speak first with `kControl / kHello` (`SessionParams`: `u32 version`, `u32 width`, `u32 height`, `u16 fps`, `u16 flags`).
   - Feature bits (`kFeatureTouch = 1`, `kFeatureAudio = 2`, `kFeatureOverlay = 4`) are negotiated by intersecting (`&`) the iPad's advertised preferences with the PC's atomic `g_pcFlags`.
   - After verifying `version == 1`, the timeout is cleared (`0`), and the PC replies with `kControl / kHelloAck` containing the configured stream dimensions, frame rate, and effective flags.

2. **Test-Pattern Video Frames (`kVideo / kFrameRawBgra`):**
   - `senderLoop()` pre-allocates a reusable buffer of `12 + width * height * 4` bytes, writing a 12-byte video subheader (`u32 width`, `u32 height`, `u32 stride = width * 4`) at offset `0`.
   - `renderPattern()` generates uncompressed BGRA pixels (`B, G, R, A=255`):
     - **Top 75%:** 8 vertical color bars (white, yellow, cyan, green, magenta, red, blue, black).
     - **Middle band:** Solid dark gray (`40, 40, 40`).
     - **Bottom 14 rows:** A 32-bit binary representation of `frameNo` rendered as 32 horizontal blocks (MSB left, white = `1`, black = `0`) for verifying frame continuity/drops.
     - **Overlay:** A 6-pixel-wide color-inverted vertical bar sweeping right by `6 px` per frame (`(frameNo * 6) % width`).
   - Frame pacing advances `next += period` and clamps `if (next < now) next = now` before `sleep_until(next)` so transient stalls never trigger a burst of catch-up frames.

3. **Keepalive, Telemetry & Live Toggles:**
   - Every `> 2,000,000 µs` (2 s), `senderLoop()` sends `kControl / kPing` with `nowUs()`. When `kControl / kPong` returns the echoed `uint64_t`, `Session::run()` computes `rttMs_`.
   - `kTelemetry / kDeviceStatus` updates the single-line console readout (`battery %`, `(charging)`, `drawing fps`, `round trip ms`).
   - Pressing `t`, `a`, or `o` in `keyLoop()` calls `g_active->toggleFromPc()`, which flips the feature and calls `pushSettings()` (serialized against `senderLoop()` via `sendMu_`), sending `kControl / kSettingsUpdate` (`u16 effectiveFlags`, `u16 0`).
   - When a switch is moved on the iPad while connected, the iPad sends `kControl / kSettingsUpdate` with the full set of features it now wants on in the first `u16`; any later bytes are ignored. The host changes only the touch, audio and overlay bits that differ from the current effective flags, keeps any other bits from `kHello`, and always replies with its own `kSettingsUpdate`.
   - A connection starts with only the features that are on at both ends. After that the latest switch wins, whichever side it was made on: `t`, `a` and `o` flip what is currently on, even if the feature is off in the iPad's settings, and the iPad can turn a feature back on that the PC turned off. The iPad saves the result as its own settings. When the connection ends, the host's switches go back to on, so the next connection starts from the iPad's settings and any key pressed on the PC in between.
   - If either side closes the socket, sends `kBye`, or fails I/O, `running_` is cleared, `shutdown(sock_, SD_BOTH)` wakes the peer thread, and `senderLoop` is joined before returning to the device-connect loop.

---

### Part 3: Virtual Display Driver (`IddCx`)

The driver (`driver/src/Driver.cpp`, `Driver.h`, `Edid.h`) is a **UMDF 2** (User-Mode Driver Framework) driver built on Microsoft's **Indirect Display Driver (IddCx 1.4)** model.

#### How UMDF + IddCx Runs in Windows
- Instead of executing in kernel memory, the compiled DLL (`IpadMonitorIdd.dll`) runs inside a user-mode driver host process (`WUDFHost.exe`).
- `driver/IpadMonitorIdd.inf` installs a root-enumerated device (`Root\IpadMonitorIdd`) under the `Display` setup class (`{4d36e968-e325-11ce-bfc1-08002be10318}`), installs the kernel-mode `WUDFRd.sys` reflector, attaches Microsoft's `IndirectKmd` (`UpperFilters`) in kernel space to bridge DXGKRNL/DWM with user mode, and enables `AllowKernelModeClients` with `ProcessSharingDisabled`.
- Files are installed directly from the Driver Store (`DefaultDestDir = 13`, `ServiceBinary = %13%\IpadMonitorIdd.dll`) with `PnpLockdown=1`.

#### Driver & Adapter Lifecycle
1. **`DriverEntry`:** Registers `IpadMonDeviceAdd` via `WdfDriverCreate`.
2. **`IpadMonDeviceAdd`:**
   - Registers `IpadMonDeviceD0Entry` (`EvtDeviceD0Entry`).
   - Configures 8 IddCx callbacks via `IDD_CX_CLIENT_CONFIG`:
     - `EvtIddCxDeviceIoControl` -> `IpadMonDeviceIoControl`
     - `EvtIddCxAdapterInitFinished` -> `IpadMonAdapterInitFinished`
     - `EvtIddCxParseMonitorDescription` -> `IpadMonParseMonitorDescription`
     - `EvtIddCxMonitorGetDefaultDescriptionModes` -> `IpadMonMonitorGetDefaultModes`
     - `EvtIddCxMonitorQueryTargetModes` -> `IpadMonMonitorQueryModes`
     - `EvtIddCxAdapterCommitModes` -> `IpadMonAdapterCommitModes`
     - `EvtIddCxMonitorAssignSwapChain` -> `IpadMonMonitorAssignSwapChain`
     - `EvtIddCxMonitorUnassignSwapChain` -> `IpadMonMonitorUnassignSwapChain`
   - Creates the `WDFDEVICE` with a `DeviceContextWrapper` context (and `EvtCleanupCallback` to `delete` the C++ `DeviceContext`), calls `IddCxDeviceInitialize`, and publishes the device interface GUID `kIpadMonInterface` (`{6c7b3f0e-5f8a-4a5e-9a6d-3c1f2b8e417d}`) so user-mode tools can find and open it.
3. **`IpadMonDeviceD0Entry` -> `DeviceContext::InitAdapter()`:**
   - When the device enters `D0` (powered on), it invokes `IddCxAdapterInitAsync` advertising `MaxMonitorsSupported = 1`, `IDDCX_TRANSMISSION_TYPE_WIRED_OTHER`, `GammaSupport = NONE`, and endpoint metadata (`"iPad Monitor Virtual Display"`).
   - Once asynchronous initialization completes, `IpadMonAdapterInitFinished` sets `adapterReady_ = true`.

#### Dynamic Monitor Creation & EDID 1.4 Generation
When user mode sends `IOCTL_IPADMON_ADD_MONITOR` (`IpadMonAddMonitor{width, height, refreshHz}`):
1. `DeviceContext::AddMonitor()` validates bounds (`320..7680` px wide, `240..4320` px tall, `24..144 Hz`) and ensures the adapter is ready and no monitor is already attached.
2. Stores the requested mode in `g_mode` and builds a fresh **128-byte EDID 1.4** block via `BuildEdid(width, height, refreshHz, ++serial_)` (`driver/src/Edid.h`). Incrementing `serial_` forces Windows not to reuse cached display configuration/mode data from an earlier virtual monitor instance.
   - **EDID layout built by `BuildEdid`:**
     - Standard 8-byte header (`00 FF FF FF FF FF FF 00`), 5-bit packed PNP manufacturer `"IPM"`, product code `0x0001`, 32-bit little-endian `serial`, manufacture date week `1` / year `2026`, EDID version `1.4`.
     - Input byte `0xA2` (digital, 8-bit color depth, HDMI-a), gamma `2.2` (`120`), feature support `0x06` (sRGB color space + preferred timing in Descriptor 1) with standard sRGB chromaticity coordinates.
     - **Descriptor 1 (bytes 54–71):** Detailed Timing Descriptor for the requested mode, clamping `w` and `h` to `4095` (EDID's 12-bit limit) with fixed reduced-blanking margins (`hBlank = 160, hFront = 48, hSync = 32, vBlank = 30, vFront = 3, vSync = 5`).
     - **Descriptor 2 (bytes 72–89):** Monitor Range Limits (`24–240 Hz` vertical, `15–255 kHz` horizontal, `660 MHz` max pixel clock).
     - **Descriptor 3 (bytes 90–107):** Monitor Name (`"iPad Monitor\n"`).
     - **Descriptor 4 (bytes 108–125):** Dummy descriptor (`0x10`).
     - **Byte 127:** Standard 8-bit additive checksum so all 128 bytes sum to `0 (mod 256)`.
3. Creates the `IDDCX_MONITOR` with `IddCxMonitorCreate` (`DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI`, `ConnectorIndex = 0`, unique `MonitorContainerId` from `CoCreateGuid`, and a `MonitorContext` WDF context) and notifies Windows with `IddCxMonitorArrival`.

#### Mode Negotiation with Windows
- **`IpadMonParseMonitorDescription`:** Rather than parsing the generated EDID bytes back out, it reads `g_mode` and calls `BuildResolutionList(w, h)`. This places the requested `(w, h)` first (`PreferredMonitorModeIdx = 0`), followed by standard smaller presets (`3840x2160`, `2560x1440`, `1920x1080`, `1600x900`, `1280x720`, `1024x768`) that fit inside `w x h`. Monitor modes set `vSyncFreqDivider = 0`.
- **`IpadMonMonitorQueryModes`:** Exposes the corresponding `IDDCX_TARGET_MODE` list (`vSyncFreqDivider = 1`, progressive scan, `hSyncFreq = vsync * height`, `pixelRate = vsync * width * height`).
- **`IpadMonMonitorGetDefaultModes`:** Returns `STATUS_NOT_IMPLEMENTED` since monitors always include an EDID.
- **`RemoveMonitor`:** Calls `IddCxMonitorDeparture(monitor_)` and clears `monitor_`.

#### D3D11 Swap-Chain Loop (`SwapChainProcessor`)
When Windows DWM begins rendering onto the virtual monitor, IddCx calls `IpadMonMonitorAssignSwapChain(swapChain, renderAdapterLuid, newFrameEvent)`:
1. `Direct3DDevice::Init()` creates an `IDXGIFactory5`, resolves the GPU adapter chosen by Windows via `EnumAdapterByLuid(renderAdapterLuid)`, and creates an `ID3D11Device` with `D3D11_CREATE_DEVICE_BGRA_SUPPORT`.
2. `SwapChainProcessor` creates a `terminateEvent_` and starts a dedicated worker thread (`RunThread`):
   - Registers the thread with Windows Multimedia Class Scheduler Service (`AvSetMmThreadCharacteristicsW(L"Distribution", ...)`).
   - Binds the `IDXGIDevice` to the IddCx swap chain via `IddCxSwapChainSetDevice`.
   - Enters the frame acquisition loop:
     - Calls `IddCxSwapChainReleaseAndAcquireBuffer(swapChain_, &buffer)`.
     - If `E_PENDING` (no newly composed frame yet), waits on `{newFrameEvent_, terminateEvent_}` (16 ms timeout) and retries unless terminated.
     - If `S_OK`, attaches `buffer.MetaData.pSurface` to a `ComPtr<IDXGIResource>` and resets it (currently discarding the surface as a stub; in Step 2b this surface—or a user-mode Desktop Duplication session—feeds the encoder), then signals completion via `IddCxSwapChainFinishedProcessingFrame`.
     - If the swap chain is abandoned (e.g., mode change, GPU reset) or `UnassignSwapChain` / `~SwapChainProcessor` signals `terminateEvent_`, the loop exits, deletes the `IDDCX_SWAPCHAIN` WDF object (`WdfObjectDelete`) so Windows can issue a new swap chain if needed, and reverts MMCSS priority.

---

### Part 4: Driver Management & IOCTL Control (`vdctl`)

`tools/vdctl/vdctl.cpp` handles both PnP device installation/lifecycle (via `setupapi.dll` + `newdev.dll`) and runtime IOCTL commands (via `common/ipad_idd_ioctl.h`).

#### PnP Device Commands (Require Administrator)
- **`vdctl install <path\to\IpadMonitorIdd.inf>`:**
  1. Validates the INF path and extracts the device class (`Display`) using `SetupDiGetINFClassW`.
  2. Creates an empty `HDEVINFO` device info list, generates a new root-enumerated devnode (`SetupDiCreateDeviceInfoW` with `DICD_GENERATE_ID`), and writes the double-NUL-terminated `REG_MULTI_SZ` hardware ID `Root\IpadMonitorIdd` to `SPDRP_HARDWAREID`.
  3. Registers the devnode with PnP (`DIF_REGISTERDEVICE`) and binds the driver package (`UpdateDriverForPlugAndPlayDevicesW` with `INSTALLFLAG_FORCE`). If binding fails, it cleans up the orphaned devnode with `DIF_REMOVE`.
  4. Immediately calls `RestartDevice` (`DIF_PROPERTYCHANGE` / `DICS_PROPCHANGE`), because freshly installed root-enumerated UMDF IddCx drivers require a stop/start cycle after initial install before Windows activates the device cleanly.
- **`vdctl restart` / `vdctl uninstall`:**
  - Enumerates present devices in the `Display` class (`DIGCF_PRESENT`), matches `SPDRP_HARDWAREID` case-insensitively against `Root\IpadMonitorIdd`, and invokes `DIF_PROPERTYCHANGE` (`restart`) or `DIF_REMOVE` (`uninstall`).

#### Runtime IOCTL Commands
`OpenDriver()` searches `SetupDiGetClassDevsW(&kIpadMonInterface, ..., DIGCF_PRESENT | DIGCF_DEVICEINTERFACE)`, resolves the symbolic device interface path via `SetupDiGetDeviceInterfaceDetailW`, and opens a file handle (`CreateFileW`) to issue `METHOD_BUFFERED` `DeviceIoControl` requests:

| Command | IOCTL Code | Direction | Payload |
| :--- | :--- | :--- | :--- |
| `vdctl add <w> <h> [hz]` | `IOCTL_IPADMON_ADD_MONITOR` (function `0x801`) | In | `IpadMonAddMonitor { width, height, refreshHz }` |
| `vdctl remove` | `IOCTL_IPADMON_REMOVE_MONITOR` (function `0x802`) | None | — |
| `vdctl status` | `IOCTL_IPADMON_GET_STATUS` (function `0x803`) | Out | `IpadMonStatus { adapterReady, monitorPresent, width, height, refreshHz }` |

---

## Known Limitations

- **No desktop capture or compression yet:** `ipad_host` streams a synthetic uncompressed BGRA test pattern (`kFrameRawBgra`), while `IpadMonitorIdd` creates the Windows display and discards rendered swap-chain frames. Requiring an active virtual monitor is deferred until display capture is implemented.
- **Single virtual monitor:** `MaxMonitorsSupported` is set to `1`, and `g_mode` in `Driver.cpp` is global rather than per-monitor.
- **Test-signing required:** Because the driver is self-signed via `package-and-sign.ps1`, Windows must run with `testsigning on` and Secure Boot disabled.
- **Windows-only:** Depends on Winsock2, WinMM, SetupAPI/NewDev, D3D11/DXGI, and UMDF 2 / IddCx 1.4.

---

## License

Licensed under the **GNU General Public License v3.0**. See [LICENSE](LICENSE) for full terms.
