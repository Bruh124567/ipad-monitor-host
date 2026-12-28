# Host startup and Windows tests

`ipad_host` checks the virtual display driver before starting USB discovery. You can run the startup tests on a Windows machine before setting up the driver, test signing or an iPad.

GitHub Actions runs the full suite and checks that the packaged host can launch the real `vdctl.exe`. See the [Windows CI/CD guide](ci-cd.md) for build logs, downloads and the scope of the smoke test.

## Run the tests on Windows

Open **Developer PowerShell for Visual Studio 2026** in `ipad-monitor-host`, the directory containing the host's `CMakeLists.txt`. Use the x64 C++ toolchain, Windows SDK and CMake 4.2 or newer for the Visual Studio 2026 generator. CTest comes with CMake. No WDK, administrator privileges, external test framework or real `vdctl.exe` is needed.

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DBUILD_TESTING=ON
cmake --build build --config Release --target startup_tests
ctest --test-dir build -C Release --output-on-failure --no-tests=error
```

Expect **five `startup` entries** when running the full suite, next to the [touch tests](touch-input.md#tests). Four are unit-test groups. The fifth exercises Windows child processes. Each entry contains several checks. All checks stay active in Release builds.

To run only the four unit-test groups, use the `unit` label after building.

```powershell
ctest --test-dir build -C Release -L unit --output-on-failure --no-tests=error
```

To rerun one group with console output, select its name. For example, this command shows the simulated setup prompts and errors.

```powershell
ctest --test-dir build -C Release -R '^startup\.setup$' -V
```

Simulated failures print some of the same error messages as the real host. A failed check prints `FAILED`, the group name, the source line and the expression that failed. CTest returns a nonzero exit code on failure. If CTest finds no tests, check that you configured the **host** with `-DBUILD_TESTING=ON` and used the same build directory and configuration for all three commands.

The test target builds the `host_startup` static library and `startup_tests.exe`. To build the host itself, run `cmake --build build --config Release --target ipad_host`. The test option defaults to off and stays cached once enabled. Reconfigure with `cmake -S . -B build -DBUILD_TESTING=OFF` to disable it.

## What the tests cover

| CTest entry | Checks |
| --- | --- |
| `startup.discovery` | Resolves single- and multi-configuration host layouts, including paths with spaces and mixed case. Checks every tool location in priority order, missing files, unsupported layouts and rejection of an invalid preferred copy. |
| `startup.parser` | Reads LF and CRLF output with and without a virtual monitor. Distinguishes ready, starting, driver-open and I/O failures. Rejects misleading text, unexpected exit codes and permission failures. |
| `startup.setup` | Covers missing prerequisites, failures during either device check, invalid menu input, quit, end of input, each missing installation file, installation by another process, installer failure and successful installation followed by delayed readiness. |
| `startup.readiness` | Checks retries after transient failures, immediate success once ready, the ten-second cutoff and the reduced timeout for a final attempt with only one second left. |
| `startup.process` | Runs a temporary copy of the test executable as a stand-in for `vdctl`. Exercises quoted paths, working directory selection, stdout and stderr capture, exit codes, termination of a sleeping child and failure to launch a missing file. |

[The test runner](../tests/startup_tests.cpp) creates temporary directories under the current user's temporary folder and removes them on normal exit. The unit tests use real file lookups against empty placeholder files. They supply device detection results, status responses, menu input, installer outcomes and a simulated clock. A simulated 45-second installation checks that readiness gets a fresh ten seconds afterward.

The process test uses the real Windows process launcher with a 500 ms deadline for the sleeping child. It needs permission to execute a temporary copy of the test binary. If a security policy blocks that, the `unit` label still runs the four groups independently. No test invokes the signing script, requests UAC, modifies certificates, installs devices or opens a USB connection.

## How startup works

The [approved startup plan](plan/host-startup-prerequisites.md) lives under `docs/plan/`. The implementation uses the following files.

| File | Responsibility |
| --- | --- |
| [src/main.cpp](../src/main.cpp) | Validates arguments, acquires the single-instance lock and calls `checkStartupPrerequisites()` before timer setup, Winsock, the device watcher or the keyboard thread. |
| [src/startup.h](../src/startup.h) and [src/startup.cpp](../src/startup.cpp) | Return `Ready`, `Quit` or `Error`. Only `Ready` continues to USB discovery. Quit releases the lock and exits with code 0. A startup error releases it and exits with code 1. |
| [src/startup_internal.h](../src/startup_internal.h) | Defines the operations and deadlines shared by the Windows implementation and the test runner. The host supplies real Windows calls and console input. |
| [CMakeLists.txt](../CMakeLists.txt) | Builds `host_startup` once for the host and tests, links SetupAPI and Shell32, and registers the optional CTest groups. |
| [driver/install-from-host.ps1](../driver/install-from-host.ps1) | Runs the existing signing script and the selected tool's install command under one elevation request. |

### Device detection and tool selection

SetupAPI enumerates present root devices and checks each hardware ID for a case-insensitive match with `Root\IpadMonitorIdd`. An enumeration failure stops startup. A failed `vdctl status` alone never triggers installation.

The host resolves the repository from `build\<configuration>\ipad_host.exe` or `build\ipad_host.exe`, independent of the current working directory. Under `tools\vdctl\build\` it tries `Release\vdctl.exe`, `RelWithDebInfo\vdctl.exe`, `Debug\vdctl.exe`, `MinSizeRel\vdctl.exe` and finally `vdctl.exe`. A copy outside `Release\` produces a warning and needs no confirmation. If the selected copy fails validation, the host reports that path and prints rebuild instructions.

| Device and tool state | Startup decision |
| --- | --- |
| Device present, tool usable | Check readiness. An unavailable device gets retries and recovery instructions. |
| Device absent, tool usable | Offer **I** to install or **Q** to quit. The expected driver-open error is accepted when validating the tool. |
| Tool missing or invalid | Stop with build instructions. If the device is also absent, include driver setup instructions. |
| Detection error or permission failure | Stop and report the error. Check access to the executable and driver. `vdctl status` works with or without elevation. |

### Installation and readiness

Invalid input repeats the prompt. End of input quits. Choosing **I** causes a second device check so that an installation completed while the prompt was open is picked up. If the device is still absent, the host checks for these four files before requesting UAC approval.

- `driver\install-from-host.ps1`
- `driver\package-and-sign.ps1`
- `driver\IpadMonitorIdd.inf`
- `driver\build\x64\Release\IpadMonitorIdd.dll`

The elevated helper runs [package-and-sign.ps1](../driver/package-and-sign.ps1) from the repository root. Signing may create a test certificate and add it to the computer's Trusted Root Certification Authorities and Trusted Publishers stores. The helper then runs the selected `vdctl.exe install` with `driver\package\IpadMonitorIdd.inf`. Helper exit code `10` indicates a signing-stage failure and `11` indicates an installation-stage failure. Cancelling UAC or any setup failure stops startup.

After installation, the original host retains its privileges and checks readiness just as it does on an ordinary launch. Each `vdctl status` process gets at most three seconds, bounded by the remaining ten-second window. The host terminates timed-out children and retries transient failures at one-second intervals. A command that already used the interval gets no extra delay.

Startup requires exit code `0` and `adapter ready: yes` on the first output line. `adapter ready: no` is retryable even with exit code `0`. `virtual monitor: none` is valid while the host streams the existing test pattern. Monitor creation, removal, resolution selection and desktop capture are outside this change.

## What still needs a Windows smoke test

The automated suite simulates the driver and installer. Use the [host build guide](../README.md#build--setup-guide) and [driver setup guide](../DRIVER.md) for a real installation on a configured test PC.

1. With the driver installed, run `.\tools\vdctl\build\Release\vdctl.exe status` and confirm `adapter ready: yes`. Run `.\build\Release\ipad_host.exe` without creating a monitor and confirm USB discovery starts. Substitute your actual configuration paths as needed.
2. With the first host running, launch a second copy and confirm the single-instance message. Connect the iPad with its companion app open and check that the test pattern streams.
3. If testing a fresh installation, check **Q**, cancellation of the UAC prompt and successful setup on separate launches while the device is absent. Only approve installation from a trusted checkout. Verify that signing and installation complete and the same host proceeds to discovery.
4. If an installed adapter remains unavailable, check Device Manager, run `vdctl restart` as administrator and repeat `vdctl status`. Confirm the host reports recovery instructions without offering a second installation.
