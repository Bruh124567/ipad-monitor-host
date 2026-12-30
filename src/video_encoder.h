// What the streaming code needs from a video encoder, whatever the codec or vendor.
#pragma once

#include <winsock2.h>
#include <windows.h>
#include <d3d11.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct EncodedPacket {
  std::vector<uint8_t> data;  // one picture; for H.264 Annex-B with SPS and PPS on every keyframe
  uint64_t ptsUs = 0;
  bool keyframe = false;
};

struct EncoderConfig {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t fps = 60;
  uint32_t bitrateBps = 20'000'000;
};

// One NV12 picture. Hardware encoders read the texture and software encoders read the pixels.
struct EncoderInput {
  ID3D11Texture2D* texture = nullptr;
  const std::vector<uint8_t>* pixels = nullptr;
};

class VideoEncoder {
 public:
  virtual ~VideoEncoder() = default;
  virtual bool isHardware() const = 0;
  virtual const std::string& name() const = 0;

  // Both append finished pictures to `out` and return false if the encoder stopped working.
  virtual bool encode(const EncoderInput& input, uint64_t ptsUs, bool forceKeyframe, std::vector<EncodedPacket>& out) = 0;
  // Collects pictures that were not ready when encode() returned.
  virtual bool poll(std::vector<EncodedPacket>& out) = 0;
  // True while a submitted picture has not come out yet.
  virtual bool busy() const = 0;
};
