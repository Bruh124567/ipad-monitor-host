// Finds the iPad over USB, does the handshake, and streams a display to it.
// Keys while running:  t = toggle touch   a = toggle audio   o = toggle overlay   q = quit

#include <winsock2.h>
#include <windows.h>
#include <conio.h>
#include <mmsystem.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "desktop_stream.h"
#include "net.h"
#include "protocol.h"
#include "startup.h"
#include "usbmux.h"
#include "virtual_monitor.h"

namespace {

struct Config {
  int width = 0;  // 0 = choose automatically
  int height = 0;
  int fps = 0;
  int bitrateMbps = 20;
  std::string monitor = "virtual";
  bool testPattern = false;
  std::string recordPath;
};

constexpr int kMaxDesktopFps = 60;
constexpr int kRecordSeconds = 10;

// Features switched on at the PC. The effective set is (iPad settings) AND (these).
std::atomic<uint16_t> g_pcFlags{proto::kAllFeatures};

class Session;
std::mutex g_activeMu;
Session* g_active = nullptr;
std::atomic<bool> g_shutdown{false};
HANDLE g_finished = nullptr;  // set once everything is cleaned up

uint64_t nowUs() {
  using namespace std::chrono;
  return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

// Colour bars, a sweeping inverted line, and a 32-bit frame counter along the bottom edge.
void renderPattern(uint8_t* px, int w, int h, uint64_t n) {
  static const uint8_t bars[8][3] = {{255, 255, 255}, {255, 255, 0}, {0, 255, 255}, {0, 255, 0},
                                     {255, 0, 255},   {255, 0, 0},   {0, 0, 255},   {0, 0, 0}};
  const int barsH = h * 3 / 4;
  const int counterTop = h - 14;
  const int cell = w / 32 > 0 ? w / 32 : 1;
  const int lineX = static_cast<int>((n * 6) % static_cast<uint64_t>(w));
  for (int y = 0; y < h; ++y) {
    uint8_t* row = px + static_cast<size_t>(y) * w * 4;
    for (int x = 0; x < w; ++x) {
      uint8_t r, g, b;
      if (y < barsH) {
        const uint8_t* c = bars[x * 8 / w];
        r = c[0]; g = c[1]; b = c[2];
      } else if (y >= counterTop) {
        const int bit = x / cell;
        const bool on = bit < 32 && ((n >> (31 - bit)) & 1u);
        r = g = b = on ? 255 : 0;
      } else {
        r = g = b = 40;
      }
      if (x >= lineX && x < lineX + 6) { r = 255 - r; g = 255 - g; b = 255 - b; }
      row[x * 4 + 0] = b;
      row[x * 4 + 1] = g;
      row[x * 4 + 2] = r;
      row[x * 4 + 3] = 255;
    }
  }
}

DesktopStreamConfig desktopConfig(const Config& c, PixelSize ipad, int ipadFps) {
  DesktopStreamConfig d;
  const PixelSize chosen{static_cast<uint32_t>(c.width), static_cast<uint32_t>(c.height)};
  d.monitor = c.monitor;
  d.maxSize = {chosen.width ? chosen.width : ipad.width, chosen.height ? chosen.height : ipad.height};
  d.fps = static_cast<uint32_t>(c.fps ? c.fps : (ipadFps > 0 ? ipadFps : kMaxDesktopFps));
  d.fps = d.fps > kMaxDesktopFps ? kMaxDesktopFps : d.fps;
  d.virtualMode = virtualMonitorMode(ipad, chosen, d.fps);
  d.bitrateBps = static_cast<uint32_t>(c.bitrateMbps) * 1'000'000u;
  return d;
}

class Session {
 public:
  Session(SOCKET s, const Config& c) : sock_(s), cfg_(c) {
    if (cfg_.width == 0) cfg_.width = 480;
    if (cfg_.height == 0) cfg_.height = 270;
    if (cfg_.fps == 0) cfg_.fps = 30;
    requested_ = c;
  }
  ~Session() { closesocket(sock_); }

  void run() {
    // Handshake: the iPad speaks first.
    DWORD timeoutMs = 5000;
    setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    proto::Header h;
    std::vector<uint8_t> body;
    proto::SessionParams hello;
    if (!recvFrame(h, body) || h.channel != proto::kControl || h.type != proto::kHello ||
        !proto::decodeSessionParams(body.data(), body.size(), hello)) {
      std::printf("[link] handshake failed (no valid Hello from the iPad)\n");
      return;
    }
    if (hello.version != proto::kVersion) {
      std::printf("[link] protocol version mismatch (iPad %u, PC %u)\n", hello.version, static_cast<unsigned>(proto::kVersion));
      return;
    }
    timeoutMs = 0;
    setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    ipadPrefs_ = hello.flags;
    std::printf("[link] iPad screen %ux%u, up to %u Hz. iPad settings: touch=%d audio=%d overlay=%d\n", hello.width,
                hello.height, hello.fps, !!(hello.flags & proto::kFeatureTouch), !!(hello.flags & proto::kFeatureAudio),
                !!(hello.flags & proto::kFeatureOverlay));

    proto::SessionParams ack;
    ack.width = static_cast<uint32_t>(cfg_.width);
    ack.height = static_cast<uint32_t>(cfg_.height);
    ack.fps = static_cast<uint16_t>(cfg_.fps);
    ack.flags = effectiveFlags();
    if (ack.flags & proto::kFeatureH264) {
      createDesktopStream(hello);
      const PixelSize size = desktop_->expectedSize();
      ack.width = size.width;
      ack.height = size.height;
      ack.fps = static_cast<uint16_t>(streamFps_);
    } else if (!cfg_.testPattern) {
      std::printf("[link] this version of the iPad app can't show the desktop (no H.264); update it. Sending a test pattern.\n");
    }
    if (!sendFrame(proto::kControl, proto::kHelloAck, 0, proto::encodeSessionParams(ack))) return;
    if (!desktop_) std::printf("[link] streaming %dx%d @ %d fps (test pattern)\n", cfg_.width, cfg_.height, cfg_.fps);

    {
      std::lock_guard<std::mutex> lk(g_activeMu);
      g_active = this;
    }
    running_ = true;
    if (g_shutdown) running_ = false;  // quit was pressed during the handshake
    std::thread sender(desktop_ ? &Session::desktopLoop : &Session::senderLoop, this);

    while (running_ && recvFrame(h, body)) {
      if (h.channel == proto::kControl && h.type == proto::kPong) {
        proto::Reader r(body.data(), body.size());
        const uint64_t sent = r.u64();
        if (r.ok()) rttMs_ = static_cast<double>(nowUs() - sent) / 1000.0;
      } else if (h.channel == proto::kControl && h.type == proto::kRequestKeyframe) {
        if (desktop_) desktop_->requestKeyframe();
      } else if (h.channel == proto::kControl && h.type == proto::kBye) {
        break;
      } else if (h.channel == proto::kTelemetry && h.type == proto::kDeviceStatus) {
        proto::DeviceStatus st;
        if (proto::decodeDeviceStatus(body.data(), body.size(), st)) {
          char bat[16];
          if (st.battery == 255) std::snprintf(bat, sizeof(bat), "?");
          else std::snprintf(bat, sizeof(bat), "%d%%", st.battery);
          std::printf("\r[ipad] battery %s%s   drawing %u fps   round trip %.1f ms   %s", bat,
                      st.charging ? " (charging)" : "", st.fps, rttMs_.load(), videoRate().c_str());
          std::fflush(stdout);
        }
      }
    }

    stop();
    sender.join();
    std::lock_guard<std::mutex> lk(g_activeMu);
    g_active = nullptr;
  }

  // Ends the session from any thread; run() returns soon after.
  void stop() {
    running_ = false;
    if (desktop_) desktop_->stop();
    shutdown(sock_, SD_BOTH);  // wakes the receiver and a blocked send
  }

  // Tells the iPad which features are now effectively on (called when a PC toggle changes).
  void pushSettings() {
    proto::Writer w;
    w.u16(effectiveFlags());
    w.u16(0);
    sendFrame(proto::kControl, proto::kSettingsUpdate, 0, w.buf);
  }

 private:
  uint16_t effectiveFlags() const { return static_cast<uint16_t>(ipadPrefs_ & g_pcFlags.load()); }

  bool recvFrame(proto::Header& h, std::vector<uint8_t>& body) {
    uint8_t raw[proto::kHeaderSize];
    if (!net::recvAll(sock_, raw, sizeof(raw))) return false;
    if (!proto::decodeHeader(raw, h)) return false;
    body.assign(h.length, 0);
    return h.length == 0 || net::recvAll(sock_, body.data(), body.size());
  }

  bool sendFrame(uint8_t channel, uint16_t type, uint64_t pts, const std::vector<uint8_t>& payload,
                 const std::vector<uint8_t>& more = {}) {
    proto::Writer w;
    proto::encodeHeader(w, channel, type, static_cast<uint32_t>(payload.size() + more.size()), pts);
    std::lock_guard<std::mutex> lk(sendMu_);
    return net::sendAll(sock_, w.buf.data(), w.buf.size()) && net::sendAll(sock_, payload.data(), payload.size()) &&
           net::sendAll(sock_, more.data(), more.size());
  }

  bool sendPingIfDue() {
    const uint64_t now = nowUs();
    if (now - lastPing_ <= 2000000) return true;
    lastPing_ = now;
    proto::Writer p;
    p.u64(now);
    return sendFrame(proto::kControl, proto::kPing, 0, p.buf);
  }

  // Frames and megabits per second sent since the last call. Empty while the test pattern is on.
  std::string videoRate() {
    if (!desktop_) return "     ";
    const uint64_t now = nowUs();
    const double seconds = static_cast<double>(now - rateSinceUs_) / 1e6;
    const uint64_t frames = sentFrames_.exchange(0), bytes = sentBytes_.exchange(0);
    rateSinceUs_ = now;
    char text[64];
    std::snprintf(text, sizeof(text), "sent %.0f fps, %.1f Mbps      ", static_cast<double>(frames) / seconds,
                  static_cast<double>(bytes) * 8 / 1e6 / seconds);
    return text;
  }

  void createDesktopStream(const proto::SessionParams& hello) {
    DesktopStreamConfig config = desktopConfig(requested_, {hello.width, hello.height}, hello.fps);
    config.sendPointer = (effectiveFlags() & proto::kFeatureCursor) != 0;
    streamFps_ = config.fps;
    DesktopStreamCallbacks callbacks;
    callbacks.video = [this](const EncodedPacket& packet, PixelSize size) {
      ++sentFrames_;
      sentBytes_ += packet.data.size();
      return sendFrame(proto::kVideo, proto::kFrameH264, packet.ptsUs,
                       proto::encodeH264Header(size.width, size.height, packet.keyframe), packet.data);
    };
    callbacks.pointerShape = [this](uint32_t id, const CursorImage& image) {
      return sendFrame(proto::kCursor, proto::kCursorShape, 0,
                       proto::encodeCursorShape(id, image.width, image.height, image.hotX, image.hotY, image.bgra));
    };
    callbacks.pointerPosition = [this](const proto::CursorPosition& position) {
      return sendFrame(proto::kCursor, proto::kCursorPosition, 0, proto::encodeCursorPosition(position));
    };
    callbacks.tick = [this] { return running_ && sendPingIfDue(); };
    desktop_ = std::make_unique<DesktopStream>(std::move(config), std::move(callbacks));
    rateSinceUs_ = nowUs();
  }

  void desktopLoop() {
    desktop_->run();
    running_ = false;
    shutdown(sock_, SD_BOTH);  // wakes the receiver
  }

  void senderLoop() {
    const int w = cfg_.width, h = cfg_.height;
    std::vector<uint8_t> payload(12 + static_cast<size_t>(w) * h * 4);
    {
      proto::Writer hdr;  // raw frame header: width, height, stride
      hdr.u32(static_cast<uint32_t>(w));
      hdr.u32(static_cast<uint32_t>(h));
      hdr.u32(static_cast<uint32_t>(w * 4));
      std::memcpy(payload.data(), hdr.buf.data(), 12);
    }
    const auto period = std::chrono::microseconds(1000000 / cfg_.fps);
    auto next = std::chrono::steady_clock::now();
    const uint64_t t0 = nowUs();
    uint64_t frameNo = 0;
    while (running_) {
      renderPattern(payload.data() + 12, w, h, frameNo++);
      const uint64_t now = nowUs();
      if (!sendFrame(proto::kVideo, proto::kFrameRawBgra, now - t0, payload)) break;
      if (!sendPingIfDue()) break;
      next += period;
      const auto t = std::chrono::steady_clock::now();
      if (next < t) next = t;  // fell behind: don't try to catch up with a burst
      std::this_thread::sleep_until(next);
    }
    running_ = false;
    shutdown(sock_, SD_BOTH);  // wakes the receiver
  }

  SOCKET sock_;
  Config cfg_;        // with the test pattern's defaults filled in
  Config requested_;  // as given on the command line
  std::unique_ptr<DesktopStream> desktop_;  // null while streaming the test pattern
  uint32_t streamFps_ = 0;
  uint64_t lastPing_ = 0;     // sender thread only
  uint64_t rateSinceUs_ = 0;  // receiver thread only
  std::atomic<uint64_t> sentFrames_{0};
  std::atomic<uint64_t> sentBytes_{0};
  uint16_t ipadPrefs_ = 0;
  std::atomic<bool> running_{false};
  std::atomic<double> rttMs_{0.0};
  std::mutex sendMu_;
};

void requestShutdown() {
  g_shutdown = true;
  std::lock_guard<std::mutex> lk(g_activeMu);
  if (g_active) g_active->stop();
}

// Ctrl+C, closing the console window, logging off. The virtual monitor must not outlive the host.
BOOL WINAPI onConsoleEvent(DWORD event) {
  requestShutdown();
  // For anything but Ctrl+C and Ctrl+Break, Windows ends the process as soon as this returns.
  if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) WaitForSingleObject(g_finished, 4500);
  return TRUE;
}

void keyLoop() {
  for (;;) {
    const int c = _getch();
    uint16_t flag = 0;
    const char* name = nullptr;
    switch (c) {
      case 't': case 'T': flag = proto::kFeatureTouch; name = "Touch"; break;
      case 'a': case 'A': flag = proto::kFeatureAudio; name = "Audio"; break;
      case 'o': case 'O': flag = proto::kFeatureOverlay; name = "Overlay"; break;
      case 'q': case 'Q': requestShutdown(); return;
      default: continue;
    }
    const uint16_t now = static_cast<uint16_t>(g_pcFlags.fetch_xor(flag) ^ flag);
    std::printf("\n[pc] %s %s\n", name, (now & flag) ? "ON" : "OFF");
    std::lock_guard<std::mutex> lk(g_activeMu);
    if (g_active) g_active->pushSettings();
  }
}

bool parseNumber(const char* text, int low, int high, int& out) {
  char* end = nullptr;
  const long v = std::strtol(text, &end, 10);
  if (end == text || *end != '\0' || v < low || v > high) return false;
  out = static_cast<int>(v);
  return true;
}

bool parseArgs(int argc, char** argv, Config& c) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--test-pattern") {
      c.testPattern = true;
      continue;
    }
    if (i + 1 >= argc) return false;
    const char* v = argv[++i];
    bool ok = false;
    if (a == "--width") ok = parseNumber(v, 64, 4096, c.width);
    else if (a == "--height") ok = parseNumber(v, 64, 4096, c.height);
    else if (a == "--fps") ok = parseNumber(v, 1, 120, c.fps);
    else if (a == "--bitrate") ok = parseNumber(v, 2, 100, c.bitrateMbps);
    else if (a == "--monitor") { c.monitor = v; ok = isValidMonitorChoice(c.monitor); }
    else if (a == "--record") { c.recordPath = v; ok = !c.recordPath.empty(); }
    if (!ok) return false;
  }
  return true;
}

// Writes a few seconds of the encoded display to a file. Needs no iPad, and no driver unless it records the virtual monitor.
int recordDisplay(const Config& cfg) {
  std::FILE* file = std::fopen(cfg.recordPath.c_str(), "wb");
  if (!file) {
    std::printf("Can't write to %s\n", cfg.recordPath.c_str());
    return 1;
  }
  uint64_t frames = 0, keyframes = 0, bytes = 0;
  bool written = true;
  const uint64_t end = nowUs() + kRecordSeconds * 1'000'000ull;
  DesktopStreamCallbacks callbacks;
  callbacks.video = [&](const EncodedPacket& packet, PixelSize) {
    ++frames;
    keyframes += packet.keyframe ? 1 : 0;
    bytes += packet.data.size();
    written = std::fwrite(packet.data.data(), 1, packet.data.size(), file) == packet.data.size();
    return written;
  };
  callbacks.tick = [&] { return !g_shutdown && nowUs() < end; };
  std::printf("Recording display \"%s\" for %d seconds...\n", cfg.monitor.c_str(), kRecordSeconds);
  // The screen of a 12.9-inch iPad Pro stands in for the connected iPad.
  DesktopStream(desktopConfig(cfg, {2732, 2048}, kMaxDesktopFps), callbacks).run();
  written = std::fclose(file) == 0 && written;
  std::printf("Recorded %llu pictures (%llu keyframes), %.1f MB, to %s\n", static_cast<unsigned long long>(frames),
              static_cast<unsigned long long>(keyframes), static_cast<double>(bytes) / 1e6, cfg.recordPath.c_str());
  return written && keyframes > 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  Config cfg;
  if (!parseArgs(argc, argv, cfg)) {
    std::printf("Usage: ipad_host [options]\n"
                "  --monitor virtual|primary|N  display to stream (default virtual; N counts active displays from 0)\n"
                "  --bitrate 2-100              video bit rate in Mbps (default 20)\n"
                "  --width N --height N         largest picture size, 64-4096 (default: the iPad's resolution)\n"
                "  --fps 1-120                  highest frame rate (default: the iPad's; at most 60 for a display)\n"
                "  --record FILE.h264           save 10 seconds of the display to a file instead of using an iPad\n"
                "  --test-pattern               stream colour bars instead of a display\n");
    return 1;
  }
  // Without this, Windows reports scaled sizes for displays that use scaling.
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (cfg.testPattern) g_pcFlags = proto::kSettingFeatures;
  // Held for the life of the process. A second launch sees it and exits.
  HANDLE instanceLock = CreateMutexW(nullptr, TRUE, L"Local\\ipad-monitor-host");
  if (!instanceLock) {
    std::printf("Could not create the single-instance lock (error %lu)\n", GetLastError());
    return 1;
  }
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    std::printf("Another iPad Monitor host is already running.\n");
    std::printf("Press any key to exit...\n");
    _getch();
    CloseHandle(instanceLock);
    return 1;
  }

  g_finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!cfg.recordPath.empty()) {
    SetConsoleCtrlHandler(onConsoleEvent, TRUE);
    timeBeginPeriod(1);
    const int code = recordDisplay(cfg);
    std::fflush(stdout);
    SetEvent(g_finished);
    return code;
  }

  const StartupResult startup = checkStartupPrerequisites();
  if (startup != StartupResult::Ready) {
    CloseHandle(instanceLock);
    return startup == StartupResult::Quit ? 0 : 1;
  }

  timeBeginPeriod(1);  // finer sleep granularity for frame pacing
  if (!winsockStart()) {
    std::printf("Winsock failed to start\n");
    return 1;
  }
  std::printf("iPad Monitor host\n");
  std::printf("Keys: t = touch on/off, a = audio on/off, o = overlay on/off, q = quit\n\n");

  DeviceWatcher watcher;
  watcher.start();
  std::thread(keyLoop).detach();
  SetConsoleCtrlHandler(onConsoleEvent, TRUE);

  bool announcedWaiting = false;
  while (!g_shutdown) {
    bool connected = false;
    const std::vector<int> ids = watcher.devices();
    for (int id : ids) {
      int result = 0;
      SOCKET s = usbmuxConnect(id, proto::kPort, &result);
      if (s == INVALID_SOCKET) continue;
      net::setNoDelay(s);
      announcedWaiting = false;
      connected = true;
      std::printf("[link] connected to the iPad app (device %d)\n", id);
      {
        Session session(s, cfg);
        session.run();
      }
      std::printf("\n[link] disconnected\n");
      break;
    }
    if (!connected) {
      if (!ids.empty() && !announcedWaiting) {
        std::printf("[link] iPad found, waiting for the iPad Monitor app to be open...\n");
        announcedWaiting = true;
      }
      if (ids.empty()) announcedWaiting = false;
      Sleep(1000);
    } else {
      Sleep(500);
    }
  }
  std::fflush(stdout);
  SetEvent(g_finished);
  ExitProcess(0);  // the key and USB threads are still running
}
