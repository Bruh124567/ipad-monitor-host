# Windows CI/CD with GitHub Actions

The [Windows build and tests workflow](../.github/workflows/windows.yml) turns a commit into a Windows x64 Release build. You can push from macOS, follow the Windows tests in [GitHub Actions](https://github.com/Bruh124567/ipad-monitor-host/actions) and download the executables on a separate test PC. The PC can stay offline during the build.

Each run builds the host, runs CTest, builds the control utility and unsigned virtual display driver, then launches the assembled host. Successful pushes and manual runs deliver a ZIP through GitHub Actions. Signing, installation and USB testing happen on the test PC.

- [Get a build for a specific commit](#get-a-build-for-a-specific-commit)
- [Run the bundle on Windows](#run-the-bundle-on-windows)
- [When the workflow runs](#when-the-workflow-runs)
- [Reproduce the Windows job](#reproduce-the-windows-job)
- [Diagnose a failure](#diagnose-a-failure)
- [Maintain the workflow](#maintain-the-workflow)

## Get a build for a specific commit

### Download from GitHub

1. Push the commit to a branch that contains [`.github/workflows/windows.yml`](../.github/workflows/windows.yml). For example, on `test`, run `git push origin test`. Use `git rev-parse HEAD` to record the commit you want to test.
2. Open [Actions](https://github.com/Bruh124567/ipad-monitor-host/actions) and select **Windows build and tests**. Match the branch and commit. If two runs appear, choose the **push** run for the ZIP.
3. Open **Windows x64 Release** to inspect the job. Expand **Run startup unit and process tests** for the test results. Wait for **Upload Windows test build** to succeed.
4. Return to the run summary. Under **Artifacts**, select **ipad-monitor-windows-x64-release**. [GitHub requires you to sign in with read access](https://docs.github.com/en/actions/how-tos/manage-workflow-runs/download-workflow-artifacts) to download artifacts.
5. Extract the complete ZIP into a new folder for that commit. Keep the directory structure intact. Reusing an old folder can mix a new host with an earlier driver or setup script.

Every run uses the same artifact name. Save the commit SHA or run URL with your test notes. The workflow requests **30 days** of retention. For longer comparisons, keep a local copy. The workflow does not create a GitHub Release or deploy to a PC.

### Verify the ZIP

Before running the build, confirm that you trust the repository, branch and commit, especially if you plan to approve driver installation. To check the download, compare the SHA-256 printed in **Upload Windows test build** with the hash of the original ZIP. Run this in the folder containing the download.

```powershell
Get-FileHash .\ipad-monitor-windows-x64-release.zip -Algorithm SHA256
```

The hexadecimal digits should match regardless of case. If they differ, check the selected run and download the ZIP again. A matching digest confirms the file matches the upload. The driver still needs local test signing for installation.

### Download with GitHub CLI

On a PC with an authenticated [GitHub CLI](https://cli.github.com/manual/gh_run_list), you can select a run without cloning the repository. This example lists recent pushes to `test`. Change the branch or repository when working in a fork.

```powershell
$repo = 'Bruh124567/ipad-monitor-host'
gh run list --repo $repo --branch test --event push --limit 10 `
  --json databaseId,workflowName,headSha,status,conclusion
```

Choose the `databaseId` of a successful **Windows build and tests** run for your commit. The ID is also the number after `/actions/runs/` in its URL. In the same PowerShell window, from a writable folder, run the following commands.

```powershell
$runId = Read-Host 'GitHub Actions run ID'
gh run view $runId --repo $repo --verbose
gh run download $runId --repo $repo --name ipad-monitor-windows-x64-release `
  --dir ".\ipad-monitor-$runId"
```

[`gh run download`](https://cli.github.com/manual/gh_run_download) extracts the selected artifact directly. Open `ipad-monitor-<run-id>` to find the bundle root. Use the browser download if you want to compare the original ZIP digest.

## Run the bundle on Windows

### Expected contents

The ZIP contains nine files. The top-level directory below represents the folder where you extracted it.

```text
ipad-monitor-<run-id>/
├── build/
│   └── Release/
│       └── ipad_host.exe
├── tools/
│   └── vdctl/
│       └── build/
│           └── Release/
│               └── vdctl.exe
├── driver/
│   ├── build/
│   │   └── x64/
│   │       └── Release/
│   │           └── IpadMonitorIdd.dll
│   ├── IpadMonitorIdd.inf
│   ├── install-from-host.ps1
│   └── package-and-sign.ps1
├── README.md
├── DRIVER.md
└── LICENSE
```

[Host startup](../src/startup.cpp) walks up from `build\Release\ipad_host.exe` to locate the bundle root, then looks for the utility under `tools\vdctl\build\`. You can launch the host from another working directory. Moving the executable alone breaks discovery.

### Start the host

Use a Windows x64 test PC that meets the [host prerequisites](../README.md#prerequisites). Open a regular PowerShell window in the extracted folder.

| State of the PC | What to do |
| --- | --- |
| Driver already installed | Run `.\tools\vdctl\build\Release\vdctl.exe status`. Look for `adapter ready: yes`. You can run the packaged executables without Visual Studio, CMake or the build kits. |
| First driver installation | Follow [DRIVER.md, section 0](../DRIVER.md#0-one-time-setup-administrator-powershell) on the test PC. The DLL is already built. Local signing still needs the SDK and WDK tools, including `signtool.exe` and `Inf2Cat.exe`. |
| Testing a driver change | Extracting a new ZIP leaves the installed driver in place. The host offers installation only when the device is absent. Check the installed driver before attributing results to a new DLL. See the [driver installation guide](../DRIVER.md#2-sign-and-install). |

```powershell
.\build\Release\ipad_host.exe --width 480 --height 270 --fps 30
```

If the device is missing, choose **Q** to exit or **I** to start setup. Only approve elevation for a trusted build. The [installer](../driver/install-from-host.ps1) runs the [signing script](../driver/package-and-sign.ps1), which may create a test certificate and add it to the computer's Trusted Root Certification Authorities and Trusted Publishers stores. The script replaces `driver\package\` in the extracted folder with a freshly signed package. The helper uses `vdctl install` to register that package.

The host waits for a ready adapter before starting USB discovery. `virtual monitor: none` is valid for test-pattern streaming. With Apple Mobile Device Service running, connect the iPad over USB and open the companion app. Confirm that the test pattern moves. To exercise the display driver, use [the optional monitor controls](../DRIVER.md#3-add-the-virtual-monitor-optional) and check Windows Display settings. See the [hardware smoke test checklist](host-startup.md#what-still-needs-a-windows-smoke-test) for the remaining checks.

## When the workflow runs

The setup lives in three files. Keep [`windows.yml`](../.github/workflows/windows.yml), [`packages.config`](../.github/ci/packages.config) and [`driver.props`](../.github/ci/driver.props) together when bringing CI to another branch or fork. The runner needs no connection to the test PC and no custom repository secrets.

If a fork has no runs, check [**Settings → Actions → General**](https://docs.github.com/en/repositories/managing-your-repositorys-settings-and-features/enabling-features-for-your-repository/managing-github-actions-settings-for-a-repository). The repository's policy must allow `actions/checkout`, `microsoft/setup-msbuild` and `actions/upload-artifact`. For a fork, select the workflow in that fork's **Actions** tab.

| GitHub event | Code tested | ZIP after success |
| --- | --- | --- |
| `push` | The pushed revision. There are no branch or path filters, so documentation changes also run CI. | Yes |
| `pull_request` | The proposed merge with the base branch on open, reopen or new commits. | No |
| `workflow_dispatch` | The revision selected for a manual run. | Yes |

A push to a branch with an open pull request can produce two runs. The [pull request run](https://docs.github.com/en/actions/reference/workflows-and-actions/events-that-trigger-workflows#pull_request) checks the merged result. It goes through staging and the smoke test, then skips the upload.

To [start a manual run](https://docs.github.com/en/actions/how-tos/manage-workflow-runs/manually-run-a-workflow), use **Actions → Windows build and tests → Run workflow**, select a branch and confirm. GitHub requires write access and a copy of the workflow on the default branch. While the workflow exists only on `test`, pushing to `test` starts it even if the button is missing on `master`.

The [concurrency group](https://docs.github.com/en/actions/how-tos/write-workflows/choose-when-workflows-run/control-workflow-concurrency) combines workflow name, event and Git ref. A newer push to the same branch cancels its previous in-progress push run. A pull request run or a different branch has its own group. The job timeout is **20 minutes**.

## Reproduce the Windows job

The [workflow](../.github/workflows/windows.yml) defines one sequential job on the [`windows-2025-vs2026` image](https://github.com/actions/runner-images/blob/main/images/windows/Windows2025-VS2026-Readme.md). The hosted runner starts clean. If a command fails, later build and upload steps are skipped. A CTest failure therefore appears before the larger driver dependencies are downloaded.

To reproduce the job locally, start in a fresh checkout of the same commit, in **Developer PowerShell for Visual Studio 2026**. Run the blocks below in order from the repository root and stop if a command fails. Use the x64 C++ workload, Windows SDK and CMake with CTest. The project minimum is 3.20, but the [Visual Studio 2026 generator](https://cmake.org/cmake/help/latest/generator/Visual%20Studio%2018%202026.html) requires CMake 4.2 or newer. The driver step also needs the Visual Studio **Windows Driver Kit** component, x64 MSBuild and `nuget.exe` on `PATH`.

### 1. Build the host and run CTest

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 `
  -DBUILD_TESTING=ON -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure --no-tests=error
```

The [root CMake project](../CMakeLists.txt) normally leaves tests disabled. Enabling `BUILD_TESTING` builds `startup_tests.exe` and `touch_tests.exe` alongside `ipad_host.exe`. They share the `host_startup` and `host_touch` static libraries with it. The Visual Studio generator supports several configurations in one build directory, so CTest's `-C Release` must match the build's `--config Release`.

The test runners ([startup](../tests/startup_tests.cpp), [touch](../tests/touch_tests.cpp)) keep their checks active in Release. With no label filter, CTest runs all registered tests.

| CTest group | Label | Timeout | Main check |
| --- | --- | --- | --- |
| `startup.discovery` | `unit` | 15 s | Locates the host root and chooses the preferred utility. |
| `startup.parser` | `unit` | 15 s | Interprets output and exit codes from `vdctl status`. |
| `startup.setup` | `unit` | 15 s | Simulates device detection, user input and installer outcomes. |
| `startup.readiness` | `unit` | 15 s | Checks retry timing and deadlines with a simulated clock. |
| `startup.process` | `integration` | 30 s | Launches a temporary copy of the test binary to check Windows process handling, output capture and timeouts. |
| `touch.decoding` | `unit` | 15 s | Accepts valid touch messages and rejects malformed ones. |
| `touch.mapping` | `unit` | 15 s | Maps picture positions to display pixels. |
| `touch.contacts` | `unit` | 15 s | Tracks fingers going down, moving, lifting and being cancelled. |
| `touch.injection` | `integration` | 30 s | Injects touches into its own window and checks what Windows delivers. |

Expect nine passing entries. `--output-on-failure` prints the failing group's output. `--no-tests=error` fails an empty suite. It does not enforce an exact count. The [startup test guide](host-startup.md#run-the-tests-on-windows) covers running just the unit tests or one failing group.

### 2. Build the control utility

```powershell
cmake -S tools/vdctl -B out/vdctl -G "Visual Studio 18 2026" -A x64 `
  -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
cmake --build out/vdctl --config Release --parallel
```

[`vdctl`](../tools/vdctl/CMakeLists.txt) is a separate CMake project. The repository tracks a machine-specific cache under `tools/vdctl/build`, so CI configures a fresh tree in `out/vdctl`. Staging copies the new executable into the layout the host searches.

Both CMake configurations select [`MultiThreaded`](https://cmake.org/cmake/help/latest/variable/CMAKE_MSVC_RUNTIME_LIBRARY.html) (`/MT`). The executables link the MSVC runtime statically. They still use Windows system libraries. The driver has its own MSBuild settings.

### 3. Restore the kits and build the unsigned driver

The workflow uses `microsoft/setup-msbuild` to select x64 MSBuild. It restores the driver build tools, headers and libraries from [Microsoft's NuGet packages](https://learn.microsoft.com/en-us/windows-hardware/drivers/install-the-wdk-using-nuget). The [package list](../.github/ci/packages.config) pins `Microsoft.Windows.WDK.x64`, `Microsoft.Windows.SDK.CPP.x64` and `Microsoft.Windows.SDK.CPP` to `10.0.28000.2526`.

```powershell
nuget install .github/ci/packages.config -OutputDirectory .github/ci/packages `
  -ExcludeVersion -NonInteractive -Source https://api.nuget.org/v3/index.json

msbuild driver/IpadMonitorIdd.vcxproj /p:Configuration=Release /p:Platform=x64 `
  /p:DirectoryBuildPropsPath="$PWD\.github\ci\driver.props" `
  /p:KitsRoot="$PWD\.github\ci\packages\Microsoft.Windows.WDK.x64\c\" `
  /p:WindowsTargetPlatformVersion=10.0.28000.0
```

Three path details matter when diagnosing a driver build.

- `-ExcludeVersion` keeps the package directory names stable. [`driver.props`](../.github/ci/driver.props) imports each package's `build\native` property sheet using those names.
- `DirectoryBuildPropsPath` loads those imports for this invocation. `KitsRoot` tells the [driver project](../driver/IpadMonitorIdd.vcxproj) where to find the IddCx 1.4 headers and stub library. Keep the trailing backslash because the project appends `Include` and `Lib` directly.
- `10.0.28000.0` is the directory version inside the kit. `10.0.28000.2526` is the NuGet package version. Check both when updating the dependencies.

The project targets UMDF 2.31 and IddCx 1.4. `SignMode=Off` and `EnableInf2cat=false` leave the DLL unsigned and catalog creation to the test PC. The [ordinary local build](../README.md#2-build-ipadmonitoridd-virtual-display-driver) uses installed kits without these CI overrides.

### 4. Assemble and smoke-test the bundle

Start with an unused `out/bundle` directory so files from earlier attempts cannot affect the result. CI copies a fixed set of files. This excludes `startup_tests.exe`, intermediate files, restored kits and the checked-in `driver/package` contents.

```powershell
New-Item -ItemType Directory -Path out/bundle/build/Release, `
  out/bundle/tools/vdctl/build/Release, out/bundle/driver/build/x64/Release | Out-Null
Copy-Item build/Release/ipad_host.exe out/bundle/build/Release/
Copy-Item out/vdctl/Release/vdctl.exe out/bundle/tools/vdctl/build/Release/
Copy-Item driver/build/x64/Release/IpadMonitorIdd.dll out/bundle/driver/build/x64/Release/
Copy-Item driver/IpadMonitorIdd.inf, driver/install-from-host.ps1, driver/package-and-sign.ps1 out/bundle/driver/
Copy-Item README.md, DRIVER.md, LICENSE out/bundle/
```

On a clean Windows machine **without the adapter**, the smoke test pipes a quit response to the real host. If the driver is already installed, follow [Start the host](#start-the-host) instead. A ready adapter skips the setup prompt and starts USB discovery.

```powershell
'Q' | & ./out/bundle/build/Release/ipad_host.exe
```

The expected log includes `[setup] IpadMonitorIdd is not installed.` and `[setup] vdctl.exe found.`. The host can reach this prompt only after locating and running the real utility and accepting its status response. Choosing **Q** exits with code 0 before elevation. The step checks the process exit code and has a one-minute timeout. It does not inspect the console text or exercise the install path.

### 5. Upload the artifact

For a successful push or manual run, `actions/upload-artifact` archives the contents of `out/bundle/`. The upload fails if it finds no files. The preceding copy commands catch missing individual inputs. The upload log records the archive size, SHA-256 digest and download URL.

A successful run confirms that the software builds, the startup suite passes and the packaged executables work together on the missing-device path. Driver loading, display changes, USB discovery and streaming still need a Windows test PC.

## Diagnose a failure

Open the first failed step in **Windows x64 Release**. Later skipped steps usually follow from that failure. To inspect just the failed steps with the CLI, use [`gh run view`](https://cli.github.com/manual/gh_run_view) with `gh run view <run-id> --repo Bruh124567/ipad-monitor-host --log-failed`, replacing `<run-id>` with the numeric ID.

| Symptom | Where to look |
| --- | --- |
| No download on a green run | Check the event. Pull requests skip upload. For pushes and manual runs, check **Upload Windows test build**, the retention period and your GitHub sign-in. |
| Run cancelled after another push | Open the latest run for that branch. Check the commit SHA before downloading. |
| CMake cannot find the generator | Check `cmake --version` and `cmake --help` for `Visual Studio 18 2026`. Confirm the x64 C++ tools are installed. |
| CMake reports a different source directory | Use a fresh build tree. In particular, keep the CI utility build in `out/vdctl`. |
| No tests found | Check `-DBUILD_TESTING=ON` on the root project. Run `ctest --test-dir build -C Release -N` to list registered tests. |
| A startup test fails | Find the `FAILED` line and source location. For example, rerun `ctest --test-dir build -C Release -R '^startup\.process$' -V`. The process test needs permission to run a temporary executable. |
| NuGet restore fails | Check the feed response, package IDs and pinned versions in **Restore matching Windows SDK and WDK**. |
| MSBuild cannot find a property sheet, `iddcx.h` or `iddcxstub.lib` | Verify the three imported files, the WDK root and the versioned `Include` and `Lib` directories. Confirm the VS driver component is installed. |
| Smoke test exits early or times out | Check the two executable paths in `out/bundle` and the host's log. On a local PC, check for another running host or an existing adapter. |
| Signing fails on the PC | Check the installed SDK and WDK tools. The CI build downloads its own kits only on the runner. Follow [manual installation](../DRIVER.md#manual-installation) to see which command failed. |
| Adapter remains unavailable | Check Device Manager and [driver readiness](../DRIVER.md#check-readiness). A successful `vdctl status` exit code alone is insufficient if it prints `adapter ready: no`. |

## Maintain the workflow

The job requests `contents: read` and sets `persist-credentials: false` on checkout. It needs no custom repository secrets or signing keys. The action references are pinned to full commit SHAs. The runner image can still receive tool updates.

- **Action or runner updates.** Check each action's release, update its SHA and version comment together, and verify that the runner still supplies the expected generator and toolchain. The run's **Set up job** log identifies the actual image.
- **SDK or WDK updates.** Update all three package versions together. Check the property sheet paths in `driver.props` and the target platform directory in the workflow. Use a clean restore to catch stale paths.
- **New startup tests.** Register them in the [root CMake project](../CMakeLists.txt). The unfiltered CTest command picks them up automatically. Update the test table and the [startup guide](host-startup.md#what-the-tests-cover).
- **Bundle changes.** Keep the staging paths, [host discovery logic](../src/startup.cpp), [setup scripts](../driver/install-from-host.ps1) and expected contents in sync. Verify a fresh extraction using the same commit that produced the artifact.

For a workflow change, check the YAML with `actionlint .github/workflows/windows.yml` if available. Then inspect a real Windows push run, confirm the expected CTest entries ran, review the smoke-test output and verify the downloaded ZIP. Keep generated build directories and restored packages out of the commit.
