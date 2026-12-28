// Captures a display, encodes it as H.264 and hands the result to callbacks.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "cursor_image.h"
#include "protocol.h"
#include "stream_size.h"
#include "video_encoder.h"

struct DesktopStreamConfig {
  std::string monitor = "virtual";  // see isValidMonitorChoice()
  PixelSize maxSize;                // larger displays are scaled down to fit
  MonitorMode virtualMode;          // used when a virtual monitor has to be added
  uint32_t fps = 60;
  uint32_t bitrateBps = 20'000'000;
  bool sendPointer = false;  // report the pointer through the callbacks instead of drawing it into the video
};

// Called on the thread inside run(). Returning false ends the stream.
struct DesktopStreamCallbacks {
  std::function<bool(const EncodedPacket& packet, PixelSize size)> video;
  std::function<bool(uint32_t shapeId, const CursorImage& image)> pointerShape;
  std::function<bool(const proto::CursorPosition& position)> pointerPosition;
  std::function<bool(proto::PauseReason reason)> paused;  // ends with the next video packet
  std::function<bool()> tick;  // several times a second, also while there is no picture
};

class DesktopStream {
 public:
  DesktopStream(DesktopStreamConfig config, DesktopStreamCallbacks callbacks);

  // Blocks until stop() or until a callback returns false. Starts over by itself after a lock screen, a display change
  // or an encoder failure.
  void run();

  // These can be called from any thread.
  void stop() { stop_ = true; }
  void requestKeyframe() { keyframeRequested_ = true; }
  // GDI name (\\.\DISPLAYn) of the display being captured, or an empty string.
  std::wstring displayName();
  // The picture size to expect: exact when the display is active, otherwise a good guess.
  PixelSize expectedSize() const;

 private:
  enum class Outcome { Stopped, Restart, EncoderFailed };

  Outcome streamDisplay(bool allowHardware, bool& usedHardware);
  bool wait(uint32_t ms, proto::PauseReason reason);
  void problem(const std::string& text);
  void setDisplayName(const std::wstring& name);

  const DesktopStreamConfig config_;
  const DesktopStreamCallbacks callbacks_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> keyframeRequested_{false};
  std::mutex nameMu_;
  std::wstring displayName_;
  std::string lastProblem_;
  uint64_t startUs_ = 0;
  uint64_t lastPtsUs_ = 0;
  uint32_t shapeId_ = 0;
  uint64_t lastVideoUs_ = 0;
  uint32_t reportedPause_ = 0;  // the PauseReason sent last, 0 while video is running
};
