#include "touch_injector.h"

#include <chrono>
#include <cstdio>
#include <cwchar>

namespace touch {

namespace {

constexpr auto kHoldInterval = std::chrono::milliseconds(50);
constexpr int kNotReadyRetries = 5;
constexpr UINT16 kIpadMonitorManufacturer = 0x0D26;  // "IPM" as Windows reports it, see driver/src/Edid.h
constexpr UINT16 kIpadMonitorProduct = 0x0001;

struct MonitorSearch {
  const wchar_t* deviceName;  // nullptr = primary
  MONITORINFOEXW info;
  bool found;
};

BOOL CALLBACK matchMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM param) {
  auto& search = *reinterpret_cast<MonitorSearch*>(param);
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (!GetMonitorInfoW(monitor, &info)) return TRUE;
  const bool match = search.deviceName ? std::wcscmp(info.szDevice, search.deviceName) == 0
                                       : (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
  if (!match) return TRUE;
  search.info = info;
  search.found = true;
  return FALSE;
}

MonitorSearch findMonitor(const wchar_t* deviceName) {
  MonitorSearch search{deviceName, {}, false};
  EnumDisplayMonitors(nullptr, nullptr, matchMonitor, reinterpret_cast<LPARAM>(&search));
  return search;
}

POINTER_FLAGS pointerFlags(Action action) {
  switch (action) {
    case Action::Down: return POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
    case Action::Update: return POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
    case Action::Up: return POINTER_FLAG_UP;
    default: return POINTER_FLAG_UP | POINTER_FLAG_CANCELED;
  }
}

}  // namespace

std::wstring primaryDisplayName() {
  const MonitorSearch search = findMonitor(nullptr);
  return search.found ? search.info.szDevice : L"";
}

std::wstring ipadDisplayName() {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  LONG result = ERROR_INSUFFICIENT_BUFFER;
  // The display layout can change between the two calls, so allow a few attempts.
  for (int i = 0; i < 3 && result == ERROR_INSUFFICIENT_BUFFER; ++i) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return L"";
    if (pathCount == 0 || modeCount == 0) return L"";
    paths.resize(pathCount);
    modes.resize(modeCount);
    result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
    if (result == ERROR_SUCCESS) paths.resize(pathCount);
  }
  if (result != ERROR_SUCCESS) return L"";

  for (const DISPLAYCONFIG_PATH_INFO& path : paths) {
    DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
    target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    target.header.size = sizeof(target);
    target.header.adapterId = path.targetInfo.adapterId;
    target.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS) continue;
    const bool edidMatches = target.flags.edidIdsValid && target.edidManufactureId == kIpadMonitorManufacturer &&
                             target.edidProductCodeId == kIpadMonitorProduct;
    if (!edidMatches && std::wcscmp(target.monitorFriendlyDeviceName, L"iPad Monitor") != 0) continue;

    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path.sourceInfo.adapterId;
    source.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS) return source.viewGdiDeviceName;
  }
  return L"";
}

TouchInjector::TouchInjector() : worker_(&TouchInjector::run, this) {}

TouchInjector::~TouchInjector() {
  {
    std::lock_guard<std::mutex> lk(mu_);
    stop_ = true;
  }
  cv_.notify_one();
  worker_.join();
}

void TouchInjector::setDisplay(const std::wstring& gdiDeviceName) {
  std::lock_guard<std::mutex> lk(mu_);
  displayName_ = gdiDeviceName;
}

void TouchInjector::setEnabled(bool enabled) {
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    if (!enabled) {
      queue_.clear();
      cancel_ = true;
    }
  }
  cv_.notify_one();
}

void TouchInjector::submit(std::vector<proto::TouchContact> contacts) {
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (!enabled_) return;
    queue_.push_back(std::move(contacts));
  }
  cv_.notify_one();
}

void TouchInjector::run() {
  // Injection and GetMonitorInfo then both use physical pixels, whatever the display scaling.
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (!InitializeTouchInjection(proto::kMaxTouches, TOUCH_FEEDBACK_DEFAULT)) {
    std::printf("\n[touch] Windows refused touch injection (error %lu)\n", GetLastError());
  }

  DisplayRect display;
  std::unique_lock<std::mutex> lk(mu_);
  while (!stop_) {
    const auto pending = [this] { return stop_ || cancel_ || !queue_.empty(); };
    if (!state_.active()) {
      cv_.wait(lk, pending);
    } else if (!cv_.wait_for(lk, kHoldInterval, pending)) {
      lk.unlock();
      inject(state_.hold());
      lk.lock();
      continue;
    }
    if (stop_) break;
    if (cancel_) {  // the queue holds only messages from after the switch, if any
      cancel_ = false;
      lk.unlock();
      inject(state_.cancelAll());
      lk.lock();
      continue;
    }
    const std::vector<proto::TouchContact> contacts = std::move(queue_.front());
    queue_.pop_front();
    lk.unlock();
    // The layout is looked up once per gesture, so a finger never jumps between displays.
    if (state_.active() || resolveDisplay(display)) inject(state_.apply(contacts, display));
    lk.lock();
  }
  lk.unlock();
  inject(state_.cancelAll());
}

bool TouchInjector::resolveDisplay(DisplayRect& out) {
  std::wstring name;
  {
    std::lock_guard<std::mutex> lk(mu_);
    name = displayName_;
  }
  if (name.empty()) name = ipadDisplayName();
  if (!name.empty()) {
    const MonitorSearch search = findMonitor(name.c_str());
    if (search.found) {
      const RECT& r = search.info.rcMonitor;
      out = {r.left, r.top, r.right - r.left, r.bottom - r.top};
      warnedNoDisplay_ = false;
      return true;
    }
  }
  if (!warnedNoDisplay_) {
    warnedNoDisplay_ = true;
    std::printf("\n[touch] ignored: the iPad's display is not active in Windows. Add it with vdctl and extend the\n"
                "        desktop onto it, or use --touch-display primary to try touch on the main display.\n");
  }
  return false;
}

void TouchInjector::inject(const std::vector<InjectedContact>& frame) {
  if (frame.empty()) return;
  std::vector<POINTER_TOUCH_INFO> contacts(frame.size());
  for (size_t i = 0; i < frame.size(); ++i) {
    POINTER_TOUCH_INFO& c = contacts[i];
    c.pointerInfo.pointerType = PT_TOUCH;
    c.pointerInfo.pointerId = frame[i].id;
    c.pointerInfo.pointerFlags = pointerFlags(frame[i].action);
    c.pointerInfo.ptPixelLocation = {frame[i].x, frame[i].y};
  }
  DWORD error = ERROR_SUCCESS;
  for (int attempt = 0; attempt <= kNotReadyRetries; ++attempt) {
    if (InjectTouchInput(static_cast<UINT32>(contacts.size()), contacts.data())) return;
    error = GetLastError();
    if (error != ERROR_NOT_READY) break;  // not ready = less than 0.1 ms since the last frame
    Sleep(1);
  }
  // Windows has cancelled every contact, so the fingers still down are ignored until they lift.
  state_ = TouchState();
  if (!warnedInjection_) {
    warnedInjection_ = true;
    std::printf("\n[touch] Windows rejected a touch (error %lu)\n", error);
  }
}

}  // namespace touch
