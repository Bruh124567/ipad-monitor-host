# Repository Guidelines

## Project Structure & Module Organization

- `src/` contains the Windows USB host, session management, networking, protocol definitions, and test-pattern streaming.
- `driver/` contains the UMDF 2 / IddCx virtual display driver, Visual Studio project, and packaging scripts.
- `common/` contains shared IOCTL definitions used by the driver and control utility.
- `tools/vdctl/` contains the command-line utility for managing virtual displays.
- `docs/` contains the project documentation.
- `docs/plan/` contains the plans for former and future implementations.

Consult `README.md` for architecture and `DRIVER.md` for driver setup. Desktop capture and video encoding remain planned features.

## Build, Test, and Development Commands

Use Windows x64, Visual Studio 2026 Developer PowerShell, and CMake. Driver development also requires a matching Windows SDK and WDK.

```powershell
# Configure and build the host
cmake -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release

# Run the test-pattern streamer
.\build\Release\ipad_host.exe --width 480 --height 270 --fps 30

# Build the driver
msbuild driver\IpadMonitorIdd.vcxproj /p:Configuration=Release /p:Platform=x64

# Build the control utility
cmake -S tools/vdctl -B tools/vdctl/build -G "Visual Studio 18 2026" -A x64
cmake --build tools/vdctl/build --config Release
```

## Coding Style & Naming Conventions

Use C++17, two-space indentation, and same-line opening braces. Follow existing component conventions, including `camelCase` host functions, `PascalCase` driver functions, and `kPascalCase` constants.

Keep MSVC `/W4` builds warning-free. No dedicated formatter or linter is configured.

## Testing Guidelines

The repository currently has no automated test framework or coverage threshold. Build affected components and perform manual smoke tests.

- Verify USB detection, connection, and test-pattern streaming with a compatible iPad client.
- For driver changes, follow `DRIVER.md` and verify `vdctl status`, `vdctl add 1920 1080`, and `vdctl remove`. Confirm display changes in Windows Settings.

## Commit & Pull Request Guidelines

Follow the existing short, imperative commit style, such as `Prevent multiple host instances`. Keep commits focused on one logical change.

Describe the change, affected components, and manual verification in pull requests. Link relevant issues and include screenshots for visible display changes.

Document every new feature, and/or milestone and put said documentation in `docs/`, also update any previously written documentation if necessary before committing.

Avoid unrelated changes to generated build files and packaged driver binaries.

Make sure the local checkout is up-to-date before making any commits.
