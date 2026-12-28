#include "virtual_monitor.h"

#include <setupapi.h>

#include <algorithm>
#include <cstdio>
#include <vector>

#include "ipad_idd_ioctl.h"

using Microsoft::WRL::ComPtr;

namespace {

// Keeps `error` from GetLastError() when it returns false.
bool callDriver(DWORD code, void* in, DWORD inSize, void* out, DWORD outSize, DWORD& error) {
  HANDLE device = INVALID_HANDLE_VALUE;
  error = ERROR_FILE_NOT_FOUND;
  HDEVINFO set = SetupDiGetClassDevsW(&kIpadMonInterface, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
  if (set == INVALID_HANDLE_VALUE) return false;
  SP_DEVICE_INTERFACE_DATA data = {};
  data.cbSize = sizeof(data);
  if (SetupDiEnumDeviceInterfaces(set, nullptr, &kIpadMonInterface, 0, &data)) {
    DWORD need = 0;
    SetupDiGetDeviceInterfaceDetailW(set, &data, nullptr, 0, &need, nullptr);
    std::vector<BYTE> buffer(std::max<size_t>(need, sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)));
    auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
    detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
    if (SetupDiGetDeviceInterfaceDetailW(set, &data, detail, need, nullptr, nullptr)) {
      device = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
      if (device == INVALID_HANDLE_VALUE) error = GetLastError();
    }
  }
  SetupDiDestroyDeviceInfoList(set);
  if (device == INVALID_HANDLE_VALUE) return false;
  DWORD returned = 0;
  const bool ok = DeviceIoControl(device, code, in, inSize, out, outSize, &returned, nullptr) && returned == outSize;
  error = ok ? ERROR_SUCCESS : GetLastError();
  CloseHandle(device);
  return ok;
}

// The GDI name (\\.\DISPLAYn) of the active display that shows the driver's monitor, or an empty string.
std::wstring virtualDisplayName() {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  LONG result = ERROR_INSUFFICIENT_BUFFER;
  // The configuration can grow between the two calls.
  for (int attempt = 0; attempt < 5 && result == ERROR_INSUFFICIENT_BUFFER; ++attempt) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return {};
    paths.resize(pathCount);
    modes.resize(modeCount);
    result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
    if (result == ERROR_SUCCESS) paths.resize(pathCount);
  }
  if (result != ERROR_SUCCESS) return {};
  for (const DISPLAYCONFIG_PATH_INFO& path : paths) {
    DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
    target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    target.header.size = sizeof(target);
    target.header.adapterId = path.targetInfo.adapterId;
    target.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS) continue;
    // The name in the EDID that driver/src/Edid.h builds.
    if (std::wstring(target.monitorFriendlyDeviceName) != L"iPad Monitor") continue;
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path.sourceInfo.adapterId;
    source.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS) return source.viewGdiDeviceName;
  }
  return {};
}

bool isIndex(const std::string& choice) {
  return !choice.empty() && choice.size() <= 2 &&
         std::all_of(choice.begin(), choice.end(), [](char c) { return c >= '0' && c <= '9'; });
}

}  // namespace

bool isValidMonitorChoice(const std::string& choice) {
  return choice == "virtual" || choice == "primary" || isIndex(choice);
}

bool findDisplay(const std::string& choice, DisplayOutput& out) {
  std::wstring name;
  if (choice == "virtual") {
    name = virtualDisplayName();
    if (name.empty()) return false;
  }
  int remaining = isIndex(choice) ? std::stoi(choice) : -1;

  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT a = 0; factory->EnumAdapters1(a, adapter.ReleaseAndGetAddressOf()) == S_OK; ++a) {
    ComPtr<IDXGIOutput> output;
    for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) == S_OK; ++o) {
      DXGI_OUTPUT_DESC desc = {};
      if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;
      bool match;
      if (choice == "virtual") match = name == desc.DeviceName;
      else if (choice == "primary") match = desc.DesktopCoordinates.left == 0 && desc.DesktopCoordinates.top == 0;
      else match = remaining-- == 0;
      if (!match) continue;
      out.adapter = adapter;
      out.desc = desc;
      return SUCCEEDED(output.As(&out.output));
    }
  }
  return false;
}

bool VirtualMonitor::ensure(const MonitorMode& mode) {
  IpadMonStatus status = {};
  DWORD error = 0;
  if (!callDriver(IOCTL_IPADMON_GET_STATUS, nullptr, 0, &status, sizeof(status), error)) {
    std::printf("[monitor] can't reach the virtual display driver (error %lu)\n", error);
    return false;
  }
  if (status.monitorPresent) {
    if (!owned_ && !announced_) {
      announced_ = true;
      std::printf("[monitor] using the virtual monitor that is already there (%ux%u @ %u Hz)\n", status.width,
                  status.height, status.refreshHz);
    }
    return true;
  }
  owned_ = false;
  IpadMonAddMonitor request = {mode.width, mode.height, mode.refreshHz};
  if (!callDriver(IOCTL_IPADMON_ADD_MONITOR, &request, sizeof(request), nullptr, 0, error)) {
    std::printf("[monitor] couldn't add a %ux%u @ %u Hz virtual monitor (error %lu)\n", mode.width, mode.height,
                mode.refreshHz, error);
    return false;
  }
  owned_ = true;
  std::printf("[monitor] added a %ux%u @ %u Hz virtual monitor\n", mode.width, mode.height, mode.refreshHz);
  return true;
}

void VirtualMonitor::release() {
  if (!owned_) return;
  owned_ = false;
  DWORD error = 0;
  if (callDriver(IOCTL_IPADMON_REMOVE_MONITOR, nullptr, 0, nullptr, 0, error)) {
    std::printf("[monitor] removed the virtual monitor\n");
  } else {
    std::printf("[monitor] couldn't remove the virtual monitor (error %lu); run vdctl remove\n", error);
  }
}
