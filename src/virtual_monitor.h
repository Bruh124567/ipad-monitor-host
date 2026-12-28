// Finds the display to capture, and adds or removes the driver's virtual monitor.
#pragma once

#include <winsock2.h>
#include <windows.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <string>

#include "stream_size.h"

// Which display to stream: "virtual", "primary", or the number of an active display counting from 0.
bool isValidMonitorChoice(const std::string& choice);

struct DisplayOutput {
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  Microsoft::WRL::ComPtr<IDXGIOutput1> output;
  DXGI_OUTPUT_DESC desc = {};

  PixelSize desktopSize() const {
    return {static_cast<uint32_t>(desc.DesktopCoordinates.right - desc.DesktopCoordinates.left),
            static_cast<uint32_t>(desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top)};
  }
};

// Returns false if no active display matches.
bool findDisplay(const std::string& choice, DisplayOutput& out);

// Adds a virtual monitor when there is none, and removes only a monitor it added itself.
class VirtualMonitor {
 public:
  VirtualMonitor() = default;
  VirtualMonitor(const VirtualMonitor&) = delete;
  VirtualMonitor& operator=(const VirtualMonitor&) = delete;
  ~VirtualMonitor() { release(); }

  // Returns true if a virtual monitor is present afterwards.
  bool ensure(const MonitorMode& mode);
  void release();

 private:
  bool owned_ = false;
  bool announced_ = false;
};
