// Injects the iPad's touches into Windows as touch input on one display.
#pragma once

#include <winsock2.h>
#include <windows.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "protocol.h"
#include "touch_state.h"

namespace touch {

// GDI device name (such as \\.\DISPLAY1) of the primary display, or empty if there is none.
std::wstring primaryDisplayName();

// GDI device name of the active "iPad Monitor" virtual display, or empty if there is none.
std::wstring ipadDisplayName();

// Thread-safe. All injection happens on one worker thread, which also keeps held fingers alive.
class TouchInjector {
 public:
  TouchInjector();
  ~TouchInjector();
  TouchInjector(const TouchInjector&) = delete;
  TouchInjector& operator=(const TouchInjector&) = delete;

  // Display that receives touches, as a GDI device name. Empty (the default) means the iPad Monitor
  // virtual display. Takes effect at the next gesture.
  void setDisplay(const std::wstring& gdiDeviceName);

  // Starts off. Switching off cancels every finger that is down.
  void setEnabled(bool enabled);

  void submit(std::vector<proto::TouchContact> contacts);

 private:
  void run();
  bool resolveDisplay(DisplayRect& out);
  void inject(const std::vector<InjectedContact>& frame);

  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::vector<proto::TouchContact>> queue_;
  std::wstring displayName_;
  bool enabled_ = false;
  bool cancel_ = false;
  bool stop_ = false;

  // Worker thread only.
  TouchState state_;
  bool warnedNoDisplay_ = false;
  bool warnedInjection_ = false;

  std::thread worker_;
};

}  // namespace touch
