// Works out the size of the encoded picture and of the virtual monitor.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

struct PixelSize {
  uint32_t width = 0;
  uint32_t height = 0;
};

// Common encoder limit per side, and the largest picture H.264 level 5.2 allows at 60 fps
// (2,073,600 macroblocks of 16x16 pixels per second).
constexpr uint32_t kMaxStreamSide = 4096;
constexpr uint32_t kMaxStreamMacroblocks = 2073600 / 60;

inline uint32_t macroblocks(PixelSize s) { return ((s.width + 15) / 16) * ((s.height + 15) / 16); }

// Scales `source` down (never up) to fit `limit` and the H.264 limits. Keeps the aspect ratio; both sides are even.
inline PixelSize fitStreamSize(PixelSize source, PixelSize limit) {
  if (source.width == 0 || source.height == 0) return {};
  const double w = source.width, h = source.height;
  double scale = 1.0;
  if (limit.width) scale = std::min(scale, limit.width / w);
  if (limit.height) scale = std::min(scale, limit.height / h);
  scale = std::min({scale, kMaxStreamSide / w, kMaxStreamSide / h});
  for (;;) {
    PixelSize out{std::max(64u, static_cast<uint32_t>(std::lround(w * scale)) & ~1u),
                  std::max(64u, static_cast<uint32_t>(std::lround(h * scale)) & ~1u)};
    if (macroblocks(out) <= kMaxStreamMacroblocks) return out;
    scale *= 0.99;
  }
}

struct MonitorMode {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t refreshHz = 0;
};

// The virtual monitor gets the iPad's resolution, unless --width and --height set another one, within what the driver
// (320x240 and up, 24 to 144 Hz) and H.264 accept.
inline MonitorMode virtualMonitorMode(PixelSize ipad, PixelSize override, uint32_t fps) {
  const PixelSize wanted{override.width ? override.width : ipad.width, override.height ? override.height : ipad.height};
  PixelSize size = fitStreamSize(wanted.width && wanted.height ? wanted : PixelSize{1920, 1080}, {});
  size.width = std::max(size.width, 320u);
  size.height = std::max(size.height, 240u);
  return {size.width, size.height, std::clamp(fps, 24u, 144u)};
}
