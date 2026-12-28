# Repository Guidelines

## Project Structure & Module Organization

- `src/` contains the Windows host: startup prerequisite checks (`startup.h`, `startup.cpp`, `startup_internal.h`, built into the `host_startup` static library), `usbmuxd` device discovery/tunneling, networking, binary wire protocol, single-instance guard, and test-pattern streaming. The `host_video` static library holds display capture, conversion, H.264 encoding and the virtual monitor lifecycle (`desktop_stream`, `capture`, `video_processor`, `h264_encoder_mf`, `virtual_monitor`).
- `PROTOCOL.md` is the one description of the messages shared with the iPad app. Change it before `src/protocol.h`.
- `tests/` contains `startup_tests.cpp`, a standalone CTest suite covering `host_startup` logic and Windows child-process handling, and `video_tests.cpp`, which covers the video path.
- `driver/` contains the UMDF 2.31 / IddCx 1.4 virtual display driver (`IpadMonitorIdd.vcxproj`, `IpadMonitorIdd.inf`, `src/`), setup/signing scripts (`install-from-host.ps1`, `package-and-sign.ps1`), and checked-in package outputs (`package/`).
- `common/` contains `ipad_idd_ioctl.h`, the shared device interface GUID, IOCTL definitions, and ABI structs used by the driver and `vdctl`.
- `tools/vdctl/` contains the CMake project and source (`vdctl.cpp`) for the virtual display CLI, plus a tracked, machine-specific `build/` cache.
- `.github/` contains the Windows x64 Release CI workflow (`workflows/windows.yml`) and NuGet SDK/WDK restore config (`ci/packages.config`, `ci/driver.props`).
- `docs/` contains project documentation (`desktop-streaming.md`, `host-startup.md`, `ci-cd.md`).
- `docs/plan/` contains plans for former and future implementations.

Consult `README.md` for architecture, `DRIVER.md` for driver setup, `docs/host-startup.md` for startup behavior and test details, and `docs/ci-cd.md` for GitHub Actions builds and troubleshooting.

At startup, `ipad_host` requires a working `IpadMonitorIdd` adapter and `vdctl.exe` before beginning USB discovery. It adds a virtual monitor when an iPad connects, unless `--monitor` selects another display.

## Build, Test, and Development Commands

Builds and tests target Windows x64 using Visual Studio 2026 Developer PowerShell and CMake. The CMake projects declare minimum version 3.20, but the `Visual Studio 18 2026` generator requires CMake 4.2 or newer. Driver builds and local test signing also require matching Windows SDK and WDK versions. On non-Windows hosts, use the `.github/workflows/windows.yml` workflow to build and run CTest.

```powershell
# Configure and build the host and startup tests
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DBUILD_TESTING=ON
cmake --build build --config Release --parallel

# Run all startup and video tests
ctest --test-dir build -C Release --output-on-failure --no-tests=error

# Run only unit tests, or a single group with verbose output
ctest --test-dir build -C Release -L unit --output-on-failure --no-tests=error
ctest --test-dir build -C Release -R '^startup\.setup$' -V

# Run the host (expects vdctl.exe under tools\vdctl\build\)
.\build\Release\ipad_host.exe

# Build the driver (unsigned; SignMode=Off and EnableInf2cat=false)
msbuild driver\IpadMonitorIdd.vcxproj /p:Configuration=Release /p:Platform=x64

# Build vdctl in a clean directory (avoids the tracked cache in tools\vdctl\build\)
cmake -S tools\vdctl -B out\vdctl -G "Visual Studio 18 2026" -A x64
cmake --build out\vdctl --config Release --parallel
```

CI notes (`.github/workflows/windows.yml`):

- Configures both CMake projects with `-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded` (`/MT`) and stages outputs under `out/bundle/`.
- Builds the driver using NuGet-restored kits (`10.0.28000.2526`, platform directory `10.0.28000.0`) via `/p:DirectoryBuildPropsPath`, `/p:KitsRoot` (with trailing backslash), and `/p:WindowsTargetPlatformVersion`.
- Runs `'Q' | & ./out/bundle/build/Release/ipad_host.exe` on a clean runner without the driver installed to validate bundle layout and `vdctl` invocation.
- At runtime, `ipad_host` resolves the repo/bundle root from its own executable path and searches `tools\vdctl\build\` in order: `Release\`, `RelWithDebInfo\`, `Debug\`, `MinSizeRel\`, then `tools\vdctl\build\`. Copy `out\vdctl\Release\vdctl.exe` into `tools\vdctl\build\Release\` when testing locally, or move the stale tracked cache aside before configuring in `tools\vdctl\build\`.

## Coding Style & Naming Conventions

Use C++17, two-space indentation, and same-line opening braces. Follow existing component conventions:

- `src/` and `tests/`: `camelCase` functions, `kPascalCase` constants, `trailing_` private members.
- `driver/src/` and `tools/vdctl/`: `PascalCase` functions, `kPascalCase` constants, `trailing_` private members (in driver classes).

Compiler warning settings:

- Host (`CMakeLists.txt`) and `vdctl` (`tools/vdctl/CMakeLists.txt`) compile with `/W4 /utf-8`; keep these warning-free.
- Driver (`driver/IpadMonitorIdd.vcxproj`) compiles with `WarningLevel` `Level3` (`/W3`) and `TreatWarningAsError=false`.

No dedicated C++ formatter or linter is configured. `.gitattributes` uses `* text=auto` for line endings. If editing `.github/workflows/windows.yml`, run `actionlint .github/workflows/windows.yml` when available.

## Testing Guidelines

Automated tests live in `tests/startup_tests.cpp` and `tests/video_tests.cpp` and are registered via CTest when `-DBUILD_TESTING=ON` (default is `OFF`). There is no external test framework or coverage threshold. Use the file's `CHECK(...)` macro rather than `assert()` so checks stay active in Release builds.

Registered CTest groups:

- `startup.discovery` (`unit`, 15 s)
- `startup.parser` (`unit`, 15 s)
- `startup.setup` (`unit`, 15 s)
- `startup.readiness` (`unit`, 15 s)
- `startup.process` (`integration`, 30 s; launches a temporary copy of the test binary)
- `video.protocol`, `video.size`, `video.annexb`, `video.cursor`, `video.convert` (`unit`, 15 s)
- `video.encoder`, `video.capture` (`integration`, 60 s; skipped without an encoder or display)

Build affected components and run CTest when changing `src/startup*`, `CMakeLists.txt`, or `tests/`. Perform manual smoke tests on Windows when changing runtime, USB, driver, or installation behavior:

- Verify `ipad_host` startup prerequisite checks (`vdctl status` reporting `adapter ready: yes`, with `virtual monitor: none` valid), USB detection, connection, and test-pattern streaming with a compatible iPad client.
- For driver or `vdctl` changes, follow `DRIVER.md` and verify `vdctl status`, `vdctl add 1920 1080`, and `vdctl remove` (plus `vdctl restart` if needed). Confirm display changes in Windows Settings.

## Commit & Pull Request Guidelines

- Follow the existing short, imperative commit style, such as `Prevent multiple host instances`. Keep commits focused on one logical change.
- Make sure the local checkout is up-to-date before making any commits.
- Describe the change, affected components, and verification (CTest and/or manual checks) in pull requests. Link relevant issues and include screenshots for visible display changes.
- Document every new feature or milestone in `docs/`, and update existing documentation as necessary before committing. When adding tests, changing SDK/WDK versions, or altering bundle paths, keep `docs/host-startup.md`, `docs/ci-cd.md`, `src/startup.cpp`, and `.github/workflows/windows.yml` in sync.
- Avoid unrelated changes to generated build files, the tracked `tools/vdctl/build/` cache, restored `.github/ci/packages/`, packaged driver binaries (`driver/package/`), or OS metadata files (e.g., `.DS_Store`).
