# iPad Monitor: virtual display driver

The host requires a ready `IpadMonitorIdd` adapter and a working `vdctl.exe` before it starts USB discovery.
`ipad_host` adds the virtual monitor when the iPad connects and removes it on disconnect, unless you added one yourself. See [desktop streaming](docs/desktop-streaming.md).

```
driver/        IddCx virtual display driver (C++, user-mode)
common/        header shared by the driver and the tool
tools/vdctl/   command-line tool: install the driver, add/remove the virtual monitor
```

## 0. One-time setup (administrator PowerShell)

1. Visual Studio 2026 with "Desktop development with C++", plus the individual component **Windows Driver Kit**.
   Install the Windows SDK and WDK matching versions (WDK 10.0.28000.x) if the installer asks.
2. Turn on test-signing (Secure Boot must be off), then reboot:
   ```
   bcdedit /set testsigning on
   ```
   Windows then shows a "Test Mode" watermark in the corner of the desktop.

## 1. Build

Run the build commands from the repository root in Developer PowerShell for VS 2026. See the [README build guide](README.md#build--setup-guide) for the host build.

Build the Release x64 driver if you need to install it.
```powershell
msbuild driver\IpadMonitorIdd.vcxproj /p:Configuration=Release /p:Platform=x64
```

Build `vdctl` even if the driver is already installed.
```powershell
cmake -S tools\vdctl -B tools\vdctl\build -G "Visual Studio 18 2026" -A x64
cmake --build tools\vdctl\build --config Release
```

The host searches `tools\vdctl\build\` in order of preference, checking `Release\`, `RelWithDebInfo\`, `Debug\`, `MinSizeRel\` and then the build directory itself. A non-Release location triggers a warning. If the first copy fails validation, rebuild it or restore its permissions.

## 2. Sign and install

### Install from the host

After step 0, launch `.\build\Release\ipad_host.exe` from regular PowerShell. A single-configuration build uses `.\build\ipad_host.exe`. Both layouts work from any working directory.

If SetupAPI confirms the device is missing and `vdctl.exe` is valid, enter **I** to install or **Q** to quit. The host checks for `driver\IpadMonitorIdd.inf`, `driver\build\x64\Release\IpadMonitorIdd.dll` and the two scripts below before requesting elevation.

1. Approve the UAC prompt only if you trust this checkout. `driver\install-from-host.ps1` runs `driver\package-and-sign.ps1` from the repository root. Signing may create `CN=iPadMonitorTestCert` and add it to the computer's **Trusted Root Certification Authorities** and **Trusted Publishers** stores.
2. The helper uses the selected `vdctl.exe` to install `driver\package\IpadMonitorIdd.inf`. The host keeps its original privileges and starts USB discovery automatically once the adapter is ready.

Cancelling UAC or a setup failure stops startup. If signing or installation fails, check step 0 and use the manual commands below to see the failing command's output. Check Device Manager before installing again to avoid creating a second device.

### Manual installation

For a missing driver, run these commands from the repository root in Administrator PowerShell.

```powershell
.\driver\package-and-sign.ps1
.\tools\vdctl\build\Release\vdctl.exe install .\driver\package\IpadMonitorIdd.inf
.\tools\vdctl\build\Release\vdctl.exe status
```

### Check readiness

Device Manager should list **iPad Monitor Virtual Display** under **Display adapters** with no warning icon. On startup and after installation, the host requires `vdctl status` to exit successfully and report `adapter ready: yes`. `virtual monitor: none` is fine. The host retries transient failures once a second for up to 10 seconds and stops each hung command after at most 3 seconds.

If the driver is installed but unavailable, run `.\tools\vdctl\build\Release\vdctl.exe restart` in Administrator PowerShell. Then run `.\tools\vdctl\build\Release\vdctl.exe status` in the same window or a regular PowerShell window. Substitute your selected build path if necessary. Resolve any access errors before restarting the host.

## 3. Add the virtual monitor (optional)

```
vdctl add 1920 1080
```
A new display appears in Settings > System > Display (extend it, set scaling there). To try another size:
```
vdctl remove
vdctl add 2732 2048 60
```
`vdctl uninstall` removes the device again.
