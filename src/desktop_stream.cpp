#include "desktop_stream.h"

#include <winsock2.h>
#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>
#include <utility>
#include <vector>

#include "capture.h"
#include "h264_encoder_mf.h"
#include "video_processor.h"
#include "virtual_monitor.h"

namespace {

constexpr uint64_t kHeartbeatUs = 500'000;  // repeat a static picture this often
constexpr uint64_t kPauseAfterUs = 1'000'000;  // shorter gaps, such as a resolution change, are not worth a message
constexpr uint32_t kMaxWaitMs = 100;        // keeps stop() and tick() responsive

uint64_t nowUs() {
  using namespace std::chrono;
  return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

std::string describe(const char* text, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
  return std::string(text) + " (" + code + ")";
}

}  // namespace

DesktopStream::DesktopStream(DesktopStreamConfig config, DesktopStreamCallbacks callbacks)
    : config_(std::move(config)), callbacks_(std::move(callbacks)) {}

std::wstring DesktopStream::displayName() {
  std::lock_guard<std::mutex> lk(nameMu_);
  return displayName_;
}

void DesktopStream::setDisplayName(const std::wstring& name) {
  std::lock_guard<std::mutex> lk(nameMu_);
  displayName_ = name;
}

PixelSize DesktopStream::expectedSize() const {
  DisplayOutput display;
  if (findDisplay(config_.monitor, display)) return fitStreamSize(display.desktopSize(), config_.maxSize);
  return fitStreamSize({config_.virtualMode.width, config_.virtualMode.height}, config_.maxSize);
}

// Sleeps while there is nothing to stream, keeping the connection alive and reporting longer pauses. Returns false when
// the stream should end.
bool DesktopStream::wait(uint32_t ms, proto::PauseReason reason) {
  const uint64_t end = nowUs() + ms * 1000ull;
  while (!stop_ && callbacks_.tick()) {
    const uint64_t now = nowUs();
    if (now - lastVideoUs_ >= kPauseAfterUs && reportedPause_ != static_cast<uint32_t>(reason)) {
      reportedPause_ = static_cast<uint32_t>(reason);
      if (!callbacks_.paused(reason)) break;
    }
    if (now >= end) return true;
    std::this_thread::sleep_for(std::chrono::microseconds(std::min<uint64_t>(end - now, kMaxWaitMs * 1000ull)));
  }
  stop_ = true;
  return false;
}

// Prints each problem once, not on every retry.
void DesktopStream::problem(const std::string& text) {
  if (text == lastProblem_) return;
  lastProblem_ = text;
  std::printf("\n%s\n", text.c_str());
}

void DesktopStream::run() {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    startUs_ = lastVideoUs_ = nowUs();
    const bool isVirtual = config_.monitor == "virtual";
    VirtualMonitor monitor;
    bool allowHardware = true;
    while (!stop_) {
      if (isVirtual && !monitor.ensure(config_.virtualMode)) {
        if (!wait(3000, proto::PauseReason::DisplayInactive)) break;
        continue;
      }
      bool usedHardware = false;
      const Outcome outcome = streamDisplay(allowHardware, usedHardware);
      setDisplayName({});
      if (outcome == Outcome::Stopped) break;
      if (outcome == Outcome::EncoderFailed && usedHardware) {
        std::printf("[video] switching to the software encoder\n");
        allowHardware = false;
        continue;
      }
      if (outcome == Outcome::EncoderFailed && !wait(2000, proto::PauseReason::Problem)) break;
    }
  }
  if (SUCCEEDED(com)) CoUninitialize();
}

DesktopStream::Outcome DesktopStream::streamDisplay(bool allowHardware, bool& usedHardware) {
  DisplayOutput display;
  // Windows needs a moment to start using a monitor that was just added.
  for (int attempt = 0; !findDisplay(config_.monitor, display); ++attempt) {
    if (attempt == 25) {
      problem(config_.monitor == "virtual"
                  ? "[monitor] Windows isn't using the iPad Monitor display yet. Press Win+P and choose Extend, or select\n"
                    "          it in Settings > System > Display and choose \"Extend desktop to this display\"."
                  : "[monitor] can't find display \"" + config_.monitor + "\"");
    }
    if (!wait(200, proto::PauseReason::DisplayInactive)) return Outcome::Stopped;
  }

  DesktopCapturer capturer;
  HRESULT hr = capturer.open(display);
  if (FAILED(hr)) {
    // Normal for as long as the lock screen or a UAC prompt is showing.
    problem(describe("[video] waiting for the desktop to become available", hr));
    const bool locked = hr == E_ACCESSDENIED || hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_SESSION_DISCONNECTED;
    return wait(500, locked ? proto::PauseReason::DesktopLocked : proto::PauseReason::Problem) ? Outcome::Restart : Outcome::Stopped;
  }
  setDisplayName(display.desc.DeviceName);

  const PixelSize desktop = display.desktopSize();
  const PixelSize size = fitStreamSize(desktop, config_.maxSize);
  EncoderConfig encoderConfig;
  encoderConfig.width = size.width;
  encoderConfig.height = size.height;
  encoderConfig.fps = config_.fps;
  encoderConfig.bitrateBps = config_.bitrateBps;
  std::unique_ptr<VideoEncoder> encoder = createH264Encoder(capturer.device(), encoderConfig, allowHardware);
  if (!encoder) {
    problem("[video] no working H.264 encoder");
    return Outcome::EncoderFailed;
  }
  usedHardware = encoder->isHardware();

  VideoProcessor processor;
  bool havePicture = false;     // the processor holds a converted picture
  bool sentKeyframe = false;    // the iPad can't use anything before the first keyframe
  bool wantKeyframe = true;
  bool pointerWasDrawn = false;
  uint64_t lastSubmitUs = 0;
  uint64_t nextFrameUs = 0;
  const uint64_t periodUs = 1'000'000 / config_.fps;
  std::vector<uint8_t> pixels;
  std::vector<EncodedPacket> packets;

  const auto sendPackets = [&] {
    for (const EncodedPacket& packet : packets) {
      sentKeyframe = sentKeyframe || packet.keyframe;
      if (!sentKeyframe) continue;
      if (!callbacks_.video(packet, size)) return false;
      lastVideoUs_ = nowUs();
      reportedPause_ = 0;
    }
    packets.clear();
    return true;
  };

  while (!stop_) {
    if (!callbacks_.tick()) return Outcome::Stopped;
    // Windows keeps collecting changes in the meantime, so waiting here never loses the newest picture.
    uint64_t now = nowUs();
    if (now < nextFrameUs) std::this_thread::sleep_for(std::chrono::microseconds(nextFrameUs - now));

    wantKeyframe = keyframeRequested_.exchange(false) || wantKeyframe;
    now = nowUs();
    uint32_t timeoutMs = kMaxWaitMs;
    if (havePicture) {
      const uint64_t since = now - lastSubmitUs;
      timeoutMs = wantKeyframe || since >= kHeartbeatUs
                      ? 0
                      : static_cast<uint32_t>(std::min<uint64_t>(kMaxWaitMs, (kHeartbeatUs - since) / 1000 + 1));
    }
    if (encoder->busy()) timeoutMs = std::min(timeoutMs, 2u);

    CaptureUpdate update;
    if (capturer.acquire(timeoutMs, update) == CaptureResult::Lost) {
      return wait(150, proto::PauseReason::DesktopLocked) ? Outcome::Restart : Outcome::Stopped;
    }
    now = nowUs();
    if (update.picture || update.pointer) nextFrameUs = std::max(nextFrameUs + periodUs, now + periodUs / 2);

    if (config_.sendPointer) {
      if (update.pointerShape && !callbacks_.pointerShape(++shapeId_, capturer.pointerImage())) return Outcome::Stopped;
      if (update.pointer) {
        proto::CursorPosition position;
        position.x = capturer.pointerX();
        position.y = capturer.pointerY();
        position.desktopWidth = desktop.width;
        position.desktopHeight = desktop.height;
        position.shapeId = shapeId_;
        position.visible = capturer.pointerVisible();
        if (!callbacks_.pointerPosition(position)) return Outcome::Stopped;
      }
    }

    const bool drawPointer = !config_.sendPointer && capturer.pointerVisible();
    const bool redraw = capturer.desktop() && (update.picture || (!config_.sendPointer && update.pointer && (drawPointer || pointerWasDrawn)));
    if (redraw) {
      if (!havePicture) {
        hr = processor.open(capturer.device(), capturer.textureSize(), size, capturer.rotation(), config_.fps);
        if (FAILED(hr) && !encoder->isHardware()) {
          std::printf("\n[video] no video support in the graphics driver; converting on the CPU, which is slow\n");
          processor.openOnCpu(capturer.device(), capturer.textureSize(), size, capturer.rotation());
          hr = S_OK;
        }
        if (FAILED(hr)) {
          problem(describe("[video] this GPU can't convert the desktop to video", hr));
          return wait(2000, proto::PauseReason::Problem) ? Outcome::Restart : Outcome::Stopped;
        }
        std::printf("\n[video] streaming %ux%u at up to %u fps, %u Mbps, with %s (%s)\n", size.width, size.height,
                    config_.fps, config_.bitrateBps / 1'000'000, encoder->name().c_str(),
                    encoder->isHardware() ? "hardware" : "software");
        lastProblem_.clear();
      }
      hr = processor.convert(drawPointer ? capturer.desktopWithPointer() : capturer.desktop());
      if (SUCCEEDED(hr) && !encoder->isHardware()) hr = processor.readBack(pixels);
      if (FAILED(hr)) {
        problem(describe("[video] converting the desktop failed", hr));
        return wait(500, proto::PauseReason::Problem) ? Outcome::Restart : Outcome::Stopped;
      }
      havePicture = true;
      pointerWasDrawn = drawPointer;
    }

    bool ok = true;
    if (redraw || (havePicture && (wantKeyframe || now - lastSubmitUs >= kHeartbeatUs))) {
      lastPtsUs_ = std::max(lastPtsUs_ + 1, now - startUs_);
      ok = encoder->encode({processor.current(), &pixels}, lastPtsUs_, wantKeyframe, packets);
      wantKeyframe = false;
      lastSubmitUs = now;
    } else {
      ok = encoder->poll(packets);
    }
    if (!sendPackets()) return Outcome::Stopped;
    if (!ok) return Outcome::EncoderFailed;
  }
  return Outcome::Stopped;
}
