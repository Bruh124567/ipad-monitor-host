#include "startup_internal.h"

#include <setupapi.h>
#include <shellapi.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace startup {

namespace fs = std::filesystem;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

constexpr wchar_t kHardwareId[] = L"Root\\IpadMonitorIdd";
constexpr const wchar_t* kConfigurations[] = {L"Release", L"RelWithDebInfo", L"Debug", L"MinSizeRel", L""};
constexpr DWORD kStatusTimeoutMs = 3000;
constexpr DWORD kReadinessTimeoutMs = 10000;
constexpr DWORD kRetryIntervalMs = 1000;

void driverBuildHelp() {
  std::fprintf(stderr,
               "Restore any missing setup scripts or INF from the driver directory in this checkout.\n"
               "Build the driver from the repository root in Developer PowerShell:\n"
               "  msbuild driver\\IpadMonitorIdd.vcxproj /p:Configuration=Release /p:Platform=x64\n"
               "Expected: driver\\build\\x64\\Release\\IpadMonitorIdd.dll\n");
}

void setupHelp() {
  std::fprintf(stderr, "For signing and installation see DRIVER.md sections 0-2 and README.md#build--setup-guide.\n");
}

void toolHelp() {
  std::fprintf(stderr,
               "Build or rebuild tools\\vdctl\\build\\Release\\vdctl.exe from the repository root:\n"
               "  cmake -S tools\\vdctl -B tools\\vdctl\\build -G \"Visual Studio 18 2026\" -A x64\n"
               "  cmake --build tools\\vdctl\\build --config Release --clean-first\n"
               "See README.md#build--setup-guide and DRIVER.md section 1.\n");
}

// Search root devices even if the driver failed to start and has no live interface.
// Only a complete enumeration without a match establishes absence.
DWORD detectDriver(bool& installed) {
  installed = false;
  HDEVINFO devices = SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
  if (devices == INVALID_HANDLE_VALUE) return GetLastError();
  const std::unique_ptr<void, decltype(&SetupDiDestroyDeviceInfoList)> set(devices, SetupDiDestroyDeviceInfoList);

  SP_DEVINFO_DATA dev = {};
  dev.cbSize = sizeof(dev);
  for (DWORD i = 0; ; ++i) {
    if (!SetupDiEnumDeviceInfo(set.get(), i, &dev)) {
      const DWORD error = GetLastError();
      return error == ERROR_NO_MORE_ITEMS ? ERROR_SUCCESS : error;
    }

    DWORD bytes = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set.get(), &dev, SPDRP_HARDWAREID, nullptr, nullptr, 0, &bytes)) {
      const DWORD error = GetLastError();
      if (error == ERROR_INVALID_DATA) continue;  // Some devices have no hardware IDs.
      if (error != ERROR_INSUFFICIENT_BUFFER) return error;
    }
    if (bytes == 0 || bytes % sizeof(wchar_t) != 0) return ERROR_INVALID_DATA;
    std::vector<wchar_t> ids(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD type = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set.get(), &dev, SPDRP_HARDWAREID, &type,
                                           reinterpret_cast<PBYTE>(ids.data()), bytes, nullptr)) {
      return GetLastError();
    }
    if (type != REG_MULTI_SZ || ids[ids.size() - 2] != L'\0') return ERROR_INVALID_DATA;
    for (const wchar_t* id = ids.data(); *id; id += std::wcslen(id) + 1) {
      if (_wcsicmp(id, kHardwareId) == 0) {
        installed = true;
        return ERROR_SUCCESS;
      }
    }
  }
}

fs::path hostExecutable() {
  std::wstring name(32768, L'\0');
  const DWORD length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
  if (length == 0 || length >= name.size()) {
    std::fprintf(stderr, "[error] Cannot locate ipad_host.exe (Win32 error %lu).\n", GetLastError());
    return {};
  }
  name.resize(length);
  return fs::path(name);
}

fs::path repositoryRoot(const fs::path& host) {
  fs::path dir = host.parent_path();
  for (const auto* config : kConfigurations) {
    if (*config && _wcsicmp(dir.filename().c_str(), config) == 0) {
      dir = dir.parent_path();
      break;
    }
  }
  if (_wcsicmp(dir.filename().c_str(), L"build") != 0) {
    std::fprintf(stderr, "[error] Expected build\\<configuration>\\ipad_host.exe or build\\ipad_host.exe.\n"
                         "See README.md#build--setup-guide.\n");
    return {};
  }
  return dir.parent_path();
}

fs::path findTool(const fs::path& root) {
  const auto build = root / L"tools\\vdctl\\build";
  for (const auto* config : kConfigurations) {
    const auto exe = build / config / L"vdctl.exe";
    const DWORD attributes = GetFileAttributesW(exe.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
      const DWORD error = GetLastError();
      if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) continue;
      std::fprintf(stderr, "[error] Cannot access %ls (Win32 error %lu). Check file permissions.\n",
                   exe.c_str(), error);
      return {};
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    if (_wcsicmp(config, L"Release") != 0) {
      std::fprintf(stderr, "[warning] Using a non-Release build of vdctl.exe.\n"
                           "[warning] A Release build is recommended.\n");
    }
    return exe;
  }
  std::fprintf(stderr, "[error] vdctl.exe not found under %ls.\n", build.c_str());
  return {};
}

bool permissionDenied(DWORD error) {
  return error == ERROR_ACCESS_DENIED || error == ERROR_ELEVATION_REQUIRED || error == ERROR_PRIVILEGE_NOT_HELD;
}

Status statusError(const char* operation, DWORD error) {
  std::fprintf(stderr, "[error] %s (Win32 error %lu).\n", operation, error);
  if (permissionDenied(error)) {
    std::fprintf(stderr, "Check that your account can run vdctl.exe and access the driver.\n");
  }
  return Status::Failed;
}

Status parseStatus(DWORD exitCode, std::string_view output) {
  const auto line = output.substr(0, output.find_first_of("\r\n"));
  if (exitCode == 0) {
    if (line == "adapter ready: yes") return Status::Ready;
    if (line == "adapter ready: no") return Status::NotReady;
  } else if (exitCode == 1) {
    // Only the open failure is expected when validating vdctl before installation.
    constexpr std::string_view open = "Can't open the driver (is it installed and running?). Win32 error ";
    constexpr std::string_view control = "DeviceIoControl failed (Win32 error ";
    const bool opening = line.substr(0, open.size()) == open;
    if (opening || line.substr(0, control.size()) == control) {
      auto number = line.substr(opening ? open.size() : control.size());
      if (!opening && !number.empty() && number.back() == ')') number.remove_suffix(1);
      DWORD error = 0;
      const auto end = number.data() + number.size();
      const auto result = std::from_chars(number.data(), end, error);
      if (result.ec == std::errc{} && result.ptr == end) {
        if (permissionDenied(error)) return statusError("vdctl status denied", error);
        return opening ? Status::CannotOpen : Status::ControlFailed;
      }
    }
  }
  std::fprintf(stderr, "[error] Unrecognized vdctl status response (exit code %lu).\n", exitCode);
  return Status::Failed;
}

DWORD remainingMs(ULONGLONG deadline, ULONGLONG now) {
  return now < deadline ? static_cast<DWORD>(deadline - now) : 0;
}

Status runStatus(const fs::path& exe, const fs::path& root, Deadlines deadlines) {
  SECURITY_ATTRIBUTES inherit = {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE reader = nullptr, writer = nullptr;
  char output[4096];
  if (!CreatePipe(&reader, &writer, &inherit, sizeof(output))) {
    return statusError("Cannot create vdctl output pipe", GetLastError());
  }
  const Handle readEnd(reader, CloseHandle);
  const Handle writeEnd(writer, CloseHandle);
  if (!SetHandleInformation(readEnd.get(), HANDLE_FLAG_INHERIT, 0)) {
    return statusError("Cannot configure vdctl output pipe", GetLastError());
  }
  HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                             OPEN_EXISTING, 0, nullptr);
  if (input == INVALID_HANDLE_VALUE) return statusError("Cannot redirect vdctl input", GetLastError());
  const Handle nullInput(input, CloseHandle);

  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = nullInput.get();
  startup.hStdOutput = startup.hStdError = writeEnd.get();
  PROCESS_INFORMATION info = {};
  std::wstring command = L"\"" + exe.native() + L"\" status";
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                      nullptr, root.c_str(), &startup, &info)) {
    return statusError("Cannot launch vdctl.exe", GetLastError());
  }
  const Handle process(info.hProcess, CloseHandle);
  CloseHandle(info.hThread);

  const DWORD wait = WaitForSingleObject(process.get(), remainingMs(deadlines.process, GetTickCount64()));
  if (wait != WAIT_OBJECT_0) {
    const DWORD error = GetLastError();
    if (!TerminateProcess(process.get(), ERROR_TIMEOUT)) {
      const DWORD stopError = GetLastError();
      if (WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0) {
        return statusError("Cannot stop vdctl status", stopError);
      }
    }
    // Termination is asynchronous. Bound cleanup by the same overall readiness deadline.
    WaitForSingleObject(process.get(), remainingMs(deadlines.overall, GetTickCount64()));
    if (wait == WAIT_TIMEOUT) return Status::TimedOut;
    return statusError("Cannot wait for vdctl status", error);
  }
  DWORD exitCode = 0;
  if (!GetExitCodeProcess(process.get(), &exitCode)) {
    return statusError("Cannot read vdctl exit code", GetLastError());
  }

  // The tool prints only a few lines. Take a bounded snapshot after exit, never wait for pipe EOF.
  DWORD size = 0;
  if (!PeekNamedPipe(readEnd.get(), output, sizeof(output), &size, nullptr, nullptr)) {
    return statusError("Cannot read vdctl status output", GetLastError());
  }
  return parseStatus(exitCode, std::string_view(output, size));
}

StartupResult toolFailure(const fs::path& exe, bool installed) {
  if (!exe.empty()) std::fprintf(stderr, "[error] Could not validate %ls.\n", exe.c_str());
  toolHelp();
  if (!installed) {
    std::fprintf(stderr, "[setup] IpadMonitorIdd is not installed.\n");
    driverBuildHelp();
    setupHelp();
  }
  return StartupResult::Error;
}

StartupResult waitForAdapter(const fs::path& exe, const fs::path& root, const Operations& ops) {
  const auto deadline = ops.now() + kReadinessTimeoutMs;
  Status status = Status::NotReady;
  bool announced = false;
  for (auto start = ops.now(); start < deadline; start = ops.now()) {
    status = ops.runStatus(exe, root, {std::min(deadline, start + kStatusTimeoutMs), deadline});
    if (status == Status::Ready) return StartupResult::Ready;
    if (status == Status::Failed) return toolFailure(exe, true);
    if (!announced) {
      std::printf("[setup] Waiting for IpadMonitorIdd to become ready...\n");
      announced = true;
    }
    const DWORD delay = remainingMs(std::min(deadline, start + kRetryIntervalMs), ops.now());
    if (delay) ops.sleep(delay);
  }
  if (status == Status::TimedOut) std::fprintf(stderr, "[error] vdctl status timed out.\n");
  if (status == Status::CannotOpen) std::fprintf(stderr, "[error] vdctl could not open the driver.\n");
  if (status == Status::ControlFailed) std::fprintf(stderr, "[error] The driver status request failed.\n");
  std::fprintf(stderr, "[error] IpadMonitorIdd did not become ready within 10 seconds.\n"
                       "Run vdctl restart in Administrator PowerShell, then check vdctl status:\n"
                       "  & \"%ls\" restart\n"
                       "  & \"%ls\" status\n"
                       "Check Device Manager and test signing. See DRIVER.md sections 0-2.\n",
               exe.c_str(), exe.c_str());
  return StartupResult::Error;
}

bool wantsInstallation(std::istream& input) {
  std::printf("[setup] IpadMonitorIdd is not installed.\n"
              "[setup] vdctl.exe found.\n\n"
              "Installing the driver requires administrator privileges\n"
              "and a configured test-signing environment.\n\n"
              "The signing script may create a test certificate and\n"
              "add it to this computer's Trusted Root Certification\n"
              "Authorities and Trusted Publishers stores.\n\n"
              "  [I] Install driver\n"
              "  [Q] Quit\n\n");
  for (;;) {
    std::printf("Choose an option: ");
    std::fflush(stdout);
    std::string choice;
    if (!std::getline(input, choice) || choice == "q" || choice == "Q") return false;
    if (choice == "i" || choice == "I") return true;
    std::printf("Enter I to install or Q to quit.\n");
  }
}

bool hasInstallFiles(const fs::path& root) {
  const auto driver = root / L"driver";
  const auto installer = driver / L"install-from-host.ps1";
  bool complete = true;
  for (const auto& file : {installer, driver / L"package-and-sign.ps1", driver / L"IpadMonitorIdd.inf",
                           driver / L"build\\x64\\Release\\IpadMonitorIdd.dll"}) {
    const DWORD attributes = GetFileAttributesW(file.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
      std::fprintf(stderr, "[error] Missing or inaccessible driver file: %ls\n", file.c_str());
      complete = false;
    }
  }
  if (!complete) driverBuildHelp();
  return complete;
}

bool installDriver(const fs::path& exe, const fs::path& root) {
  const auto installer = root / L"driver\\install-from-host.ps1";
  wchar_t systemDir[MAX_PATH];
  const UINT length = GetSystemDirectoryW(systemDir, MAX_PATH);
  if (!length || length >= MAX_PATH) {
    std::fprintf(stderr, "[error] Cannot locate the Windows system directory.\n");
    return false;
  }
  const auto powershell = fs::path(systemDir) / L"WindowsPowerShell\\v1.0\\powershell.exe";
  // Pass both absolute paths as arguments, never interpolate them into PowerShell source.
  const std::wstring args = L"-NoProfile -NonInteractive -File \"" + installer.native() +
                            L"\" -Vdctl \"" + exe.native() + L"\"";
  SHELLEXECUTEINFOW launch = {};
  launch.cbSize = sizeof(launch);
  launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  launch.lpVerb = L"runas";
  launch.lpFile = powershell.c_str();
  launch.lpParameters = args.c_str();
  launch.lpDirectory = root.c_str();
  launch.nShow = SW_SHOWNORMAL;
  if (!ShellExecuteExW(&launch)) {
    const DWORD error = GetLastError();
    if (error == ERROR_CANCELLED) {
      std::fprintf(stderr, "[setup] Elevation cancelled. Run the host again to retry installation.\n");
    } else {
      std::fprintf(stderr, "[error] Cannot start %ls as administrator (Win32 error %lu).\n",
                   powershell.c_str(), error);
    }
    return false;
  }
  const Handle process(launch.hProcess, CloseHandle);
  DWORD exitCode = 0;
  if (!process || WaitForSingleObject(process.get(), INFINITE) != WAIT_OBJECT_0 ||
      !GetExitCodeProcess(process.get(), &exitCode)) {
    std::fprintf(stderr, "[error] Cannot confirm installation. Check Device Manager and vdctl status.\n");
    return false;
  }
  if (exitCode == 0) return true;
  if (exitCode == 10) {
    std::fprintf(stderr, "[error] Signing failed. Check the SDK/WDK and run driver\\package-and-sign.ps1 "
                         "in Administrator PowerShell for details.\n");
  } else if (exitCode == 11) {
    std::fprintf(stderr, "[error] vdctl install failed for driver\\package\\IpadMonitorIdd.inf.\n"
                         "Check test signing and Device Manager before retrying.\n");
  } else {
    std::fprintf(stderr, "[error] PowerShell setup failed (exit code %lu). Check script permissions for %ls.\n",
                 exitCode, installer.c_str());
  }
  return false;
}

bool checkInstallation(bool& installed, const Operations& ops) {
  const DWORD error = ops.detectDriver(installed);
  if (error == ERROR_SUCCESS) return true;
  std::fprintf(stderr, "[error] SetupAPI could not check for %ls (Win32 error %lu).\n"
                       "Check Device Manager and permissions before retrying. See DRIVER.md sections 0-2.\n",
               kHardwareId, error);
  return false;
}

StartupResult check(const fs::path& host, std::istream& input, const Operations& ops) {
  bool installed = false;
  if (!checkInstallation(installed, ops)) return StartupResult::Error;
  const auto root = repositoryRoot(host);
  if (root.empty()) return StartupResult::Error;
  const auto exe = findTool(root);
  if (exe.empty()) return toolFailure(exe, installed);

  if (!installed) {
    const auto deadline = ops.now() + kStatusTimeoutMs;
    const auto status = ops.runStatus(exe, root, {deadline, deadline});
    if (status != Status::CannotOpen && status != Status::Ready && status != Status::NotReady) {
      if (status == Status::TimedOut) std::fprintf(stderr, "[error] vdctl status timed out.\n");
      return toolFailure(exe, installed);
    }
    if (!wantsInstallation(input)) return StartupResult::Quit;
    // The device may have been installed elsewhere while the prompt was open.
    if (!checkInstallation(installed, ops)) return StartupResult::Error;
    if (!installed && (!hasInstallFiles(root) || !ops.installDriver(exe, root))) {
      setupHelp();
      return StartupResult::Error;
    }
  }
  return waitForAdapter(exe, root, ops);
}

}  // namespace startup

StartupResult checkStartupPrerequisites() {
  const auto host = startup::hostExecutable();
  if (host.empty()) return StartupResult::Error;
  const startup::Operations ops{startup::detectDriver, startup::runStatus, startup::installDriver,
                                GetTickCount64, Sleep};
  return startup::check(host, std::cin, ops);
}
