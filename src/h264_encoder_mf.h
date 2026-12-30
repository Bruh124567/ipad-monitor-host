// H.264 encoding with Windows Media Foundation.
#pragma once

#include <memory>

#include "video_encoder.h"

// Prefers the hardware encoder of the GPU behind `device`, then falls back to Microsoft's software encoder.
// Without a device, or with allowHardware = false, only the software encoder is tried. Returns null if none works.
std::unique_ptr<VideoEncoder> createH264Encoder(ID3D11Device* device, const EncoderConfig& config, bool allowHardware);
