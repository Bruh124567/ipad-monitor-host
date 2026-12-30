// Pointer images: conversion from the three formats Windows reports, and drawing into a BGRA picture.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

enum class CursorFormat { Monochrome, Color, MaskedColor };

// Clockwise turn from the captured texture to the desktop the user sees.
enum class Rotation { None, Cw90, Cw180, Cw270 };

struct CursorImage {
  uint32_t width = 0;
  uint32_t height = 0;
  int32_t hotX = 0;
  int32_t hotY = 0;
  std::vector<uint8_t> bgra;  // straight alpha, no row padding
};

// Windows pointers can invert the screen below them (the text I-beam does). A plain picture can't, so inverted pixels
// become white with a black outline, which shows up on any background.
// For Monochrome, `height` counts both stacked masks, as DXGI reports it. Returns an empty image if the data is short.
inline CursorImage convertCursor(CursorFormat format, uint32_t width, uint32_t height, uint32_t pitch,
                                 const std::vector<uint8_t>& data) {
  CursorImage out;
  const bool mono = format == CursorFormat::Monochrome;
  const uint32_t rows = mono ? height / 2 : height;
  const size_t rowBytes = mono ? (static_cast<size_t>(width) + 7) / 8 : static_cast<size_t>(width) * 4;
  if (width == 0 || rows == 0 || width > 1024 || rows > 1024 || pitch < rowBytes ||
      data.size() < static_cast<size_t>(pitch) * (mono ? rows * 2 : rows)) {
    return out;
  }
  out.width = width;
  out.height = rows;
  out.bgra.assign(static_cast<size_t>(width) * rows * 4, 0);
  std::vector<uint8_t> inverted(static_cast<size_t>(width) * rows, 0);
  const auto put = [&](size_t i, uint8_t b, uint8_t g, uint8_t r, uint8_t a) {
    out.bgra[i * 4] = b;
    out.bgra[i * 4 + 1] = g;
    out.bgra[i * 4 + 2] = r;
    out.bgra[i * 4 + 3] = a;
  };
  for (uint32_t y = 0; y < rows; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const size_t i = static_cast<size_t>(y) * width + x;
      if (mono) {
        const uint8_t bit = static_cast<uint8_t>(0x80u >> (x % 8));
        const bool andBit = (data[static_cast<size_t>(y) * pitch + x / 8] & bit) != 0;
        const bool xorBit = (data[static_cast<size_t>(y + rows) * pitch + x / 8] & bit) != 0;
        const uint8_t v = xorBit ? 255 : 0;
        if (!andBit) put(i, v, v, v, 255);
        else inverted[i] = xorBit;
        continue;
      }
      const uint8_t* s = &data[static_cast<size_t>(y) * pitch + static_cast<size_t>(x) * 4];
      if (format == CursorFormat::Color) put(i, s[0], s[1], s[2], s[3]);
      else if (s[3] == 0) put(i, s[0], s[1], s[2], 255);
      else inverted[i] = s[0] || s[1] || s[2];
    }
  }
  for (uint32_t y = 0; y < rows; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const size_t i = static_cast<size_t>(y) * width + x;
      if (inverted[i]) {
        put(i, 255, 255, 255, 255);
        continue;
      }
      if (out.bgra[i * 4 + 3] != 0) continue;
      bool outline = false;
      for (uint32_t ny = y ? y - 1 : 0; ny <= std::min(y + 1, rows - 1); ++ny) {
        for (uint32_t nx = x ? x - 1 : 0; nx <= std::min(x + 1, width - 1); ++nx) {
          outline = outline || inverted[static_cast<size_t>(ny) * width + nx];
        }
      }
      if (outline) put(i, 0, 0, 0, 255);
    }
  }
  return out;
}

struct PlacedCursor {
  CursorImage image;
  int32_t x = 0;
  int32_t y = 0;
};

// Turns a pointer placed on the desktop into one placed on the captured texture, which Windows leaves unrotated.
inline PlacedCursor toTextureSpace(const CursorImage& src, int32_t x, int32_t y, Rotation rotation, uint32_t textureWidth,
                                   uint32_t textureHeight) {
  if (rotation == Rotation::None) return {src, x, y};
  const int32_t w = static_cast<int32_t>(src.width), h = static_cast<int32_t>(src.height);
  const int32_t tw = static_cast<int32_t>(textureWidth), th = static_cast<int32_t>(textureHeight);
  const bool swap = rotation != Rotation::Cw180;
  PlacedCursor out;
  out.image.width = swap ? src.height : src.width;
  out.image.height = swap ? src.width : src.height;
  out.image.bgra.resize(src.bgra.size());
  if (rotation == Rotation::Cw90) { out.x = y; out.y = th - x - w; }
  else if (rotation == Rotation::Cw180) { out.x = tw - x - w; out.y = th - y - h; }
  else { out.x = tw - y - h; out.y = x; }
  for (int32_t sy = 0; sy < h; ++sy) {
    for (int32_t sx = 0; sx < w; ++sx) {
      int32_t dx, dy;
      if (rotation == Rotation::Cw90) { dx = sy; dy = w - 1 - sx; }
      else if (rotation == Rotation::Cw180) { dx = w - 1 - sx; dy = h - 1 - sy; }
      else { dx = h - 1 - sy; dy = sx; }
      std::copy_n(&src.bgra[(static_cast<size_t>(sy) * w + sx) * 4], 4,
                  &out.image.bgra[(static_cast<size_t>(dy) * out.image.width + dx) * 4]);
    }
  }
  return out;
}

// Blends the part of `cursor` that starts at (fromX, fromY) over a width x height block of BGRA pixels.
inline void blendCursor(const CursorImage& cursor, uint32_t fromX, uint32_t fromY, uint8_t* bgra, size_t pitch,
                        uint32_t width, uint32_t height) {
  for (uint32_t y = 0; y < height && fromY + y < cursor.height; ++y) {
    for (uint32_t x = 0; x < width && fromX + x < cursor.width; ++x) {
      const uint8_t* s = &cursor.bgra[(static_cast<size_t>(fromY + y) * cursor.width + fromX + x) * 4];
      uint8_t* d = bgra + y * pitch + static_cast<size_t>(x) * 4;
      const unsigned a = s[3];
      for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>((s[c] * a + d[c] * (255 - a) + 127) / 255);
    }
  }
}
