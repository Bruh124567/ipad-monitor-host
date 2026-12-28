// Tests for the parts of the video path that need no driver or iPad. The capture test needs a display.
#include <winsock2.h>
#include <windows.h>
#include <objbase.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include "annexb.h"
#include "cursor_image.h"
#include "desktop_stream.h"
#include "h264_encoder_mf.h"
#include "nv12_convert.h"
#include "protocol.h"
#include "stream_size.h"

namespace {

using Bytes = std::vector<uint8_t>;

constexpr int kSkipped = 77;

// Keep checks active in Release builds, where assert() is disabled.
void require(bool passed, const char* expression, int line) {
  if (!passed) {
    throw std::runtime_error("video_tests.cpp:" + std::to_string(line) + ": " + expression);
  }
}
#define CHECK(expression) require((expression), #expression, __LINE__)

// The byte layouts here are copied from PROTOCOL.md, not from the encoder functions.
void testProtocol() {
  CHECK(proto::kRequestKeyframe == 7 && proto::kFrameH264 == 2 && proto::kCursor == 5);
  CHECK(proto::kFeatureH264 == 8 && proto::kFeatureCursor == 16);
  CHECK((proto::kSettingFeatures & proto::kCapabilityFeatures) == 0);

  CHECK(proto::encodeH264Header(2732, 2048, true) == (Bytes{0xAC, 0x0A, 0, 0, 0x00, 0x08, 0, 0, 1, 0, 0, 0}));
  CHECK(proto::encodeH264Header(2, 2, false).size() == proto::kH264HeaderSize);

  proto::CursorPosition position;
  position.x = -1;
  position.y = 2;
  position.desktopWidth = 3;
  position.desktopHeight = 4;
  position.shapeId = 5;
  position.visible = true;
  CHECK(proto::encodeCursorPosition(position) ==
        (Bytes{0xFF, 0xFF, 0xFF, 0xFF, 2, 0, 0, 0, 3, 0, 0, 0, 4, 0, 0, 0, 5, 0, 0, 0, 1, 0, 0, 0}));
  CHECK(proto::encodeCursorShape(1, 1, 1, -1, 0, {9, 8, 7, 6}) ==
        (Bytes{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 9, 8, 7, 6}));
  CHECK(proto::kVideoPaused == 3);
}

bool same(PixelSize a, PixelSize b) { return a.width == b.width && a.height == b.height; }

void testSize() {
  CHECK(same(fitStreamSize({1920, 1080}, {2732, 2048}), {1920, 1080}));  // never enlarged
  CHECK(same(fitStreamSize({3840, 2160}, {2732, 2048}), {2732, 1536}));  // 1536.75, rounded down to even
  CHECK(same(fitStreamSize({1367, 769}, {}), {1366, 768}));
  CHECK(same(fitStreamSize({1080, 1920}, {2732, 2048}), {1080, 1920}));
  CHECK(same(fitStreamSize({0, 0}, {100, 100}), {0, 0}));
  for (const PixelSize source : {PixelSize{7680, 4320}, PixelSize{4320, 7680}, PixelSize{5120, 1440}, PixelSize{4096, 4096}}) {
    const PixelSize out = fitStreamSize(source, {});
    CHECK(out.width <= kMaxStreamSide && out.height <= kMaxStreamSide && macroblocks(out) <= kMaxStreamMacroblocks);
    CHECK(out.width % 2 == 0 && out.height % 2 == 0);
    const double stretched = (static_cast<double>(out.width) / out.height) / (static_cast<double>(source.width) / source.height);
    CHECK(stretched > 0.99 && stretched < 1.01);
  }

  const MonitorMode native = virtualMonitorMode({2732, 2048}, {}, 60);
  CHECK(native.width == 2732 && native.height == 2048 && native.refreshHz == 60);
  const MonitorMode chosen = virtualMonitorMode({2732, 2048}, {1920, 1080}, 10);
  CHECK(chosen.width == 1920 && chosen.height == 1080 && chosen.refreshHz == 24);
  const MonitorMode tiny = virtualMonitorMode({2732, 2048}, {64, 64}, 60);
  CHECK(tiny.width == 320 && tiny.height == 240);
}

void testAnnexB() {
  const Bytes sps{0, 0, 0, 1, 0x67, 1, 2}, pps{0, 0, 0, 1, 0x68, 3}, idr{0, 0, 1, 0x65, 4, 5}, slice{0, 0, 0, 1, 0x41, 6};
  const Bytes aud{0, 0, 0, 1, 0x09, 0xF0};
  const auto join = [](std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts) out.insert(out.end(), part.begin(), part.end());
    return out;
  };

  const Bytes stream = join({sps, pps, idr});
  const auto nals = annexb::split(stream.data(), stream.size());
  CHECK(nals.size() == 3);
  CHECK(nals[0].type == annexb::kSps && nals[0].begin == 0 && nals[0].end == 7);
  CHECK(nals[1].type == annexb::kPps && nals[1].begin == 7 && nals[1].end == 13);
  CHECK(nals[2].type == annexb::kIdr && nals[2].begin == 13 && nals[2].end == stream.size());
  CHECK(annexb::split(stream.data(), 0).empty());
  CHECK(annexb::split(stream.data(), 3).empty());

  annexb::ParameterSets sets;
  CHECK(!sets.complete());
  const Bytes header = join({sps, pps});
  sets.set(header.data(), header.size());
  CHECK(sets.complete());
  const auto prepared = [&](Bytes data, bool keyframe) {
    CHECK(sets.prepare(data) == keyframe);
    return data;
  };
  CHECK(prepared(slice, false) == slice);
  CHECK(prepared(idr, true) == join({sps, pps, idr}));
  CHECK(prepared(join({aud, idr}), true) == join({aud, sps, pps, idr}));
  CHECK(prepared(join({sps, idr}), true) == join({sps, pps, idr}));
  CHECK(prepared(stream, true) == stream);
  // Parameter sets that change in the stream replace the old ones.
  const Bytes newSps{0, 0, 0, 1, 0x67, 9};
  prepared(join({newSps, pps, idr}), true);
  CHECK(prepared(idr, true) == join({newSps, pps, idr}));
}

void testCursor() {
  const Bytes black{0, 0, 0, 255}, white{255, 255, 255, 255}, clear{0, 0, 0, 0};
  const auto pixel = [](const CursorImage& image, uint32_t x, uint32_t y) {
    const auto at = image.bgra.begin() + static_cast<std::ptrdiff_t>((y * image.width + x) * 4);
    return Bytes(at, at + 4);
  };

  // One row of eight pixels: black, white, clear, clear, inverted, clear, clear, clear.
  const CursorImage mono = convertCursor(CursorFormat::Monochrome, 8, 2, 1, {0x3F, 0x48});
  CHECK(mono.width == 8 && mono.height == 1);
  CHECK(pixel(mono, 0, 0) == black && pixel(mono, 1, 0) == white && pixel(mono, 2, 0) == clear);
  CHECK(pixel(mono, 3, 0) == black && pixel(mono, 4, 0) == white && pixel(mono, 5, 0) == black);  // outline
  CHECK(pixel(mono, 6, 0) == clear);

  // The row padding (pitch 12, 8 used) must not end up in the image.
  const CursorImage color = convertCursor(CursorFormat::Color, 2, 1, 12, {1, 2, 3, 4, 5, 6, 7, 8, 99, 99, 99, 99});
  CHECK(color.bgra == (Bytes{1, 2, 3, 4, 5, 6, 7, 8}));

  const CursorImage masked = convertCursor(CursorFormat::MaskedColor, 4, 1, 16, {1, 2, 3, 0, 0, 0, 0, 255, 0, 0, 0, 255, 9, 9, 9, 255});
  CHECK(pixel(masked, 0, 0) == (Bytes{1, 2, 3, 255}) && pixel(masked, 1, 0) == clear);
  CHECK(pixel(masked, 2, 0) == black && pixel(masked, 3, 0) == white);

  CHECK(convertCursor(CursorFormat::Color, 4, 4, 16, Bytes(10)).bgra.empty());
  CHECK(convertCursor(CursorFormat::Color, 4, 4, 4, Bytes(64)).bgra.empty());

  // Drawing on the unrotated texture has to show the pointer upright on the rotated desktop.
  CursorImage arrow;
  arrow.width = 2;
  arrow.height = 3;
  for (uint8_t i = 0; i < 6; ++i) arrow.bgra.insert(arrow.bgra.end(), {i, i, i, 255});
  for (const Rotation rotation : {Rotation::None, Rotation::Cw90, Rotation::Cw180, Rotation::Cw270}) {
    constexpr int32_t w = 10, h = 7, atX = 4, atY = 3;  // texture size and desktop position
    const PlacedCursor placed = toTextureSpace(arrow, atX, atY, rotation, w, h);
    int found = 0;
    for (uint32_t y = 0; y < placed.image.height; ++y) {
      for (uint32_t x = 0; x < placed.image.width; ++x) {
        const int32_t tx = placed.x + static_cast<int32_t>(x), ty = placed.y + static_cast<int32_t>(y);
        int32_t dx = tx, dy = ty;  // where this texture pixel shows up on the desktop
        if (rotation == Rotation::Cw90) { dx = h - 1 - ty; dy = tx; }
        if (rotation == Rotation::Cw180) { dx = w - 1 - tx; dy = h - 1 - ty; }
        if (rotation == Rotation::Cw270) { dx = ty; dy = w - 1 - tx; }
        CHECK(dx >= atX && dx < atX + 2 && dy >= atY && dy < atY + 3);
        CHECK(pixel(placed.image, x, y)[0] == (dy - atY) * 2 + (dx - atX));
        ++found;
      }
    }
    CHECK(found == 6);
  }

  // Half-transparent white over black, skipping the first column, inside a padded block.
  CursorImage dot;
  dot.width = 2;
  dot.height = 1;
  dot.bgra = {0, 0, 0, 0, 255, 255, 255, 128};
  Bytes block(16, 0);
  blendCursor(dot, 1, 0, block.data(), 8, 2, 2);
  CHECK(block[0] == 128 && block[1] == 128 && block[2] == 128);
  for (size_t i = 3; i < block.size(); ++i) CHECK(block[i] == 0);
}

void testConvert() {
  // BT.709 video range values for white, black, red, green and blue.
  const struct { Bytes bgra; int y, u, v; } colors[] = {
      {{255, 255, 255, 255}, 235, 128, 128}, {{0, 0, 0, 255}, 16, 128, 128}, {{0, 0, 255, 255}, 63, 102, 240},
      {{0, 255, 0, 255}, 173, 42, 26},       {{255, 0, 0, 255}, 32, 240, 118}};
  Bytes out;
  for (const auto& color : colors) {
    Bytes picture;
    for (int i = 0; i < 4; ++i) picture.insert(picture.end(), color.bgra.begin(), color.bgra.end());
    bgraToNv12(picture.data(), 8, {2, 2}, Rotation::None, {4, 4}, out);
    CHECK(out.size() == 24);
    for (size_t i = 0; i < 16; ++i) CHECK(std::abs(out[i] - color.y) <= 1);
    for (size_t i = 16; i < 24; ++i) CHECK(std::abs(out[i] - (i % 2 ? color.v : color.u)) <= 1);
  }
  // A white top left texture corner moves clockwise with the rotation.
  Bytes corner(4 * 2 * 4, 0);  // 4 x 2 pixels
  for (size_t y = 0; y < 2; ++y) {
    for (size_t i = 0; i < 8; ++i) corner[y * 16 + i] = 255;  // left half white
  }
  bgraToNv12(corner.data(), 16, {4, 2}, Rotation::None, {4, 2}, out);
  CHECK(out[0] == 235 && out[3] == 16);
  bgraToNv12(corner.data(), 16, {4, 2}, Rotation::Cw90, {2, 4}, out);
  CHECK(out[0] == 235 && out[1] == 235 && out[6] == 16 && out[7] == 16);  // left becomes top
  bgraToNv12(corner.data(), 16, {4, 2}, Rotation::Cw180, {4, 2}, out);
  CHECK(out[0] == 16 && out[3] == 235);
  bgraToNv12(corner.data(), 16, {4, 2}, Rotation::Cw270, {2, 4}, out);
  CHECK(out[0] == 16 && out[7] == 235);  // left becomes bottom
}

// Runs moving pictures through Microsoft's software encoder.
int testEncoder() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  EncoderConfig config;
  config.width = 1366;  // not a multiple of 16, like an iPad's 2732
  config.height = 1024;
  config.fps = 60;
  config.bitrateBps = 8'000'000;
  const auto encoder = createH264Encoder(nullptr, config, false);
  if (!encoder) {
    std::printf("no usable encoder on this PC\n");
    return kSkipped;
  }
  std::printf("%s\n", encoder->name().c_str());
  CHECK(!encoder->isHardware());

  Bytes picture(config.width * config.height * 3 / 2, 128);
  std::vector<EncodedPacket> packets;
  constexpr int kFrames = 40, kForcedAt = 25;
  for (int i = 0; i < kFrames; ++i) {
    for (uint32_t y = 0; y < config.height; ++y) {
      for (uint32_t x = 0; x < config.width; ++x) picture[y * config.width + x] = static_cast<uint8_t>(16 + (x + y + i * 4) % 200);
    }
    const size_t before = packets.size();
    CHECK(encoder->encode({nullptr, &picture}, static_cast<uint64_t>(i) * 16'667, i == kForcedAt, packets));
    CHECK(packets.size() == before + 1);  // low latency: every picture comes out straight away
  }
  for (int i = 0; i < kFrames; ++i) {
    const EncodedPacket& packet = packets[static_cast<size_t>(i)];
    CHECK(packet.keyframe == (i == 0 || i == kForcedAt));
    CHECK(i == 0 || packet.ptsUs > packets[static_cast<size_t>(i) - 1].ptsUs);
    bool sps = false, pps = false;
    for (const annexb::Nal& nal : annexb::split(packet.data.data(), packet.data.size())) {
      sps = sps || nal.type == annexb::kSps;
      pps = pps || nal.type == annexb::kPps;
    }
    CHECK(!packet.keyframe || (sps && pps));
  }
  return 0;
}

// Streams the main display for a few seconds, optionally to a file that video players can open.
int testCapture(const char* path) {
  std::FILE* file = path ? std::fopen(path, "wb") : nullptr;
  CHECK(!path || file);
  const auto start = std::chrono::steady_clock::now();
  const auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
  DesktopStreamConfig config;
  config.monitor = "primary";
  config.maxSize = {2732, 2048};
  DesktopStream* running = nullptr;
  std::vector<EncodedPacket> packets;
  bool asked = false;
  DesktopStreamCallbacks callbacks;
  callbacks.video = [&](const EncodedPacket& packet, PixelSize) {
    if (file) std::fwrite(packet.data.data(), 1, packet.data.size(), file);
    packets.push_back(packet);
    return true;
  };
  int pauses = 0;
  callbacks.paused = [&](proto::PauseReason) {
    ++pauses;
    return true;
  };
  callbacks.tick = [&] {
    if (!asked && elapsed() > 3) {
      asked = true;
      running->requestKeyframe();
    }
    return elapsed() < 6;
  };
  DesktopStream stream(config, callbacks);
  running = &stream;
  stream.run();
  if (file) std::fclose(file);
  if (packets.empty()) {
    std::printf("this PC can't capture its display\n");
    return kSkipped;
  }
  int keyframes = 0;
  for (size_t i = 0; i < packets.size(); ++i) {
    keyframes += packets[i].keyframe ? 1 : 0;
    CHECK(i == 0 || packets[i].ptsUs > packets[i - 1].ptsUs);
  }
  std::printf("%zu pictures, %d keyframes\n", packets.size(), keyframes);
  CHECK(packets[0].keyframe);
  CHECK(pauses == 0);
  CHECK(keyframes >= 2);       // the first one and the requested one
  CHECK(packets.size() >= 6);  // a static desktop still repeats twice a second
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string group = argc >= 2 ? argv[1] : "";
  try {
    if (group == "protocol") testProtocol();
    else if (group == "size") testSize();
    else if (group == "annexb") testAnnexB();
    else if (group == "cursor") testCursor();
    else if (group == "convert") testConvert();
    else if (group == "capture") return testCapture(argc > 2 ? argv[2] : nullptr);
    else if (group == "encoder") return testEncoder();
    else {
      std::fprintf(stderr, "Usage: video_tests protocol|size|annexb|cursor|convert|encoder|capture [FILE.h264]\n");
      return 2;
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
  std::printf("%s: passed\n", group.c_str());
  return 0;
}
