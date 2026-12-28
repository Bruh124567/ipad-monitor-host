// BGRA to NV12 on the CPU, for PCs and virtual machines whose graphics driver has no video processor.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "cursor_image.h"
#include "stream_size.h"

// Turns and scales `source` (nearest pixel) to `target`, and converts full-range sRGB to BT.709 video range.
// `target` must have even sides.
inline void bgraToNv12(const uint8_t* bgra, size_t pitch, PixelSize source, Rotation rotation, PixelSize target,
                       std::vector<uint8_t>& nv12) {
  const size_t tw = target.width, th = target.height;
  nv12.resize(tw * th * 3 / 2);
  const bool swap = rotation == Rotation::Cw90 || rotation == Rotation::Cw270;
  const size_t dw = swap ? source.height : source.width, dh = swap ? source.width : source.height;
  std::vector<size_t> columns(tw);  // desktop column for each target column
  for (size_t x = 0; x < tw; ++x) columns[x] = (2 * x + 1) * dw / (2 * tw);
  const auto pixel = [&](size_t x, size_t dy) {
    const size_t dx = columns[x];
    size_t sx = dx, sy = dy;
    if (rotation == Rotation::Cw90) { sx = dy; sy = source.height - 1 - dx; }
    else if (rotation == Rotation::Cw180) { sx = source.width - 1 - dx; sy = source.height - 1 - dy; }
    else if (rotation == Rotation::Cw270) { sx = source.width - 1 - dy; sy = dx; }
    return bgra + sy * pitch + sx * 4;
  };
  // Coefficients are scaled by 65536 and include the 219/255 and 224/255 range factors.
  for (size_t y = 0; y < th; y += 2) {
    int sums[3];
    uint8_t* uv = &nv12[tw * th + y / 2 * tw];
    const size_t rows[2] = {(2 * y + 1) * dh / (2 * th), (2 * y + 3) * dh / (2 * th)};
    for (size_t x = 0; x < tw; x += 2) {
      sums[0] = sums[1] = sums[2] = 0;
      for (size_t j = 0; j < 2; ++j) {
        for (size_t i = 0; i < 2; ++i) {
          const uint8_t* p = pixel(x + i, rows[j]);
          const int b = p[0], g = p[1], r = p[2];
          nv12[(y + j) * tw + x + i] = static_cast<uint8_t>(16 + ((11966 * r + 40254 * g + 4064 * b + 32768) >> 16));
          sums[0] += b;
          sums[1] += g;
          sums[2] += r;
        }
      }
      const int b = sums[0], g = sums[1], r = sums[2];  // four times the average
      uv[x] = static_cast<uint8_t>((128 * 262144 + 28784 * b - 22189 * g - 6595 * r + 131072) >> 18);
      uv[x + 1] = static_cast<uint8_t>((128 * 262144 + 28784 * r - 26145 * g - 2639 * b + 131072) >> 18);
    }
  }
}
