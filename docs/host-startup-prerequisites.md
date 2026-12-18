# Host startup prerequisite checks and driver installation

## Summary

Require a working `IpadMonitorIdd` driver and a valid `vdctl.exe` before starting USB discovery and streaming. Accept non-Release builds of `vdctl` with a non-blocking warning.

An active virtual monitor will be mandatory once display capture is implemented. Defer that check until then.

## Startup behavior

Run prerequisite checks after argument validation and the single-instance guard, before initializing Winsock or starting background threads.

1. Detect the installed driver using Windows SetupAPI and the existing `Root\IpadMonitorIdd` hardware ID.
2. Locate `vdctl.exe` under `.\tools\vdctl\build\` in the following order.
   - `Release\vdctl.exe`
   - `RelWithDebInfo\vdctl.exe`
   - `Debug\vdctl.exe`
   - `MinSizeRel\vdctl.exe`
   - `vdctl.exe` for single-configuration builds
3. Use the first matching executable. If it is outside the Release directory, display a warning and continue without requiring confirmation.

```text
[warning] Using a non-Release build of vdctl.exe.
[warning] A Release build is recommended.
```

Resolve paths relative to the repository root using the host executable's location so launching from another working directory also works.

| Driver | vdctl | Host behavior |
|---|---|---|
| Installed and ready | Release | Continue startup |
| Installed and ready | Other build | Warn and continue |
| Installed | Missing | Show build instructions and exit |
| Missing | Present | Show setup instructions and offer Install or Quit |
| Missing | Missing | Show instructions for both prerequisites and exit |
| Installed but unavailable | Present | Show recovery instructions and exit |

When the driver is installed and the tool is present, run `vdctl status`. Require a successful exit and `adapter ready: yes`. The current tool can exit successfully even when it reports `adapter ready: no`.

## Installation workflow

When the driver is missing and `vdctl` is available, display an interactive prompt.

```text
[setup] IpadMonitorIdd is not installed.
[setup] vdctl.exe found.

Installing the driver requires administrator privileges
and a configured test-signing environment.

  [I] Install driver
  [Q] Quit

Choose an option:
```

When the user chooses Install, perform the following steps.

1. Verify that the signing script, driver INF, and compiled Release x64 driver DLL exist.
2. Request UAC elevation for signing and installation only. Keep the host at its original privilege level.
3. Execute the signing script from the repository root.

   ```powershell
   .\driver\package-and-sign.ps1
   ```

4. Install the signed driver using the previously located `vdctl.exe`. Substitute the detected build path for the Release path when necessary.

   ```powershell
   .\tools\vdctl\build\Release\vdctl.exe install .\driver\package\IpadMonitorIdd.inf
   ```

5. Run `vdctl status` using the same executable from the original host process.
6. Retry status checks once per second for up to 10 seconds. Continue normal startup automatically once the command succeeds and reports `adapter ready: yes`.

Quit exits without starting the host. Invalid menu input repeats the prompt. Stop on signing failure, installation failure, cancelled elevation, or verification timeout and display actionable recovery instructions.

## Implementation changes

- Add a dedicated startup prerequisite module under `src/`.
- Link the host against `setupapi` and `shell32` through CMake.
- Use Windows process APIs with absolute, correctly quoted paths. Wait for child processes and inspect their exit codes and status output.
- Distinguish driver detection errors from genuine absence to prevent duplicate device installation. Never offer installation based solely on a failed status check.
- Preserve the existing `vdctl` commands and signing script.
- Include expected file paths and references to [DRIVER.md](../DRIVER.md) sections 0–2 and the [README build instructions](../README.md#build--setup-guide) in relevant error messages.
- Recommend `vdctl restart` and `vdctl status` when an installed adapter is unavailable.
- Update both documentation files to explain the new startup requirements and interactive installer.

## Verification

- Build the host on Windows x64 with MSVC `/W4`.
- Test every prerequisite combination in the table.
- Verify Release preference when multiple `vdctl` builds exist.
- Verify non-Release builds produce a warning without interrupting startup.
- Test successful installation, cancelled UAC, missing build output, signing failure, and installation failure.
- Confirm an unavailable adapter blocks startup.
- Confirm a ready adapter with `virtual monitor: none` permits startup during this development stage.
- Test launching from another working directory and a repository path containing spaces.
- Verify existing USB detection, streaming, and single-instance protection.

## Deferred functionality

Enforce the active virtual monitor requirement after display capture is implemented. For now, require a ready virtual display adapter, allow startup without an active monitor, and continue streaming the existing test pattern. Leave virtual monitor creation, removal, resolution configuration, and display capture unchanged.
