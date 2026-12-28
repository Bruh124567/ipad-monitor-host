// Injects the iPad's input into Windows: touches on one display, or pointer movement in Trackpad mode.
#pragma once

#include <winsock2.h>
#include <windows.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <variant>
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

  // Starts off. Switching off cancels every finger that is down and releases held buttons.
  void setEnabled(bool enabled);

  void submit(std::vector<proto::TouchContact> contacts) { enqueue(std::move(contacts)); }
  void submit(const proto::PointerInput& input) { enqueue(input); }

 private:
  using Message = std::variant<std::vector<proto::TouchContact>, proto::PointerInput>;

  void enqueue(Message message);
  void run();
  bool resolveDisplay(DisplayRect& out);
  void inject(const std::vector<InjectedContact>& frame);
  void movePointer(const proto::PointerInput& input);
  void releaseAll();

  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Message> queue_;
  std::wstring displayName_;
  bool enabled_ = false;
  bool cancel_ = false;
  bool stop_ = false;

  // Worker thread only.
  TouchState state_;
  uint8_t buttons_ = 0;
  bool warnedNoDisplay_ = false;
  bool warnedInjection_ = false;
  bool warnedPointer_ = false;

  std::thread worker_;
};

}  // namespace touch
