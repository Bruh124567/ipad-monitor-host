// Converts captured BGRA pictures to NV12 on the GPU, scaling and rotating them on the way.
#pragma once

#include <winsock2.h>
#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <vector>

#include "cursor_image.h"
#include "stream_size.h"

class VideoProcessor {
 public:
  HRESULT open(ID3D11Device* device, PixelSize source, PixelSize target, Rotation rotation, uint32_t fps);
  // Slow replacement for graphics drivers without a video processor. Pictures only come out of readBack().
  void openOnCpu(ID3D11Device* device, PixelSize source, PixelSize target, Rotation rotation);

  // Converts `bgra` into the next texture of the ring and makes that the current picture.
  HRESULT convert(ID3D11Texture2D* bgra);
  // The last converted picture, or null when converting on the CPU.
  ID3D11Texture2D* current() const { return ring_[index_].Get(); }
  // Copies the current picture to memory: all Y rows, then all UV rows, without padding.
  HRESULT readBack(std::vector<uint8_t>& nv12);

 private:
  HRESULT readTexture(ID3D11Texture2D* texture, D3D11_MAPPED_SUBRESOURCE& mapped);

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11VideoDevice> videoDevice_;
  Microsoft::WRL::ComPtr<ID3D11VideoContext1> videoContext_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;
  // An encoder can still be reading a picture while the next one is converted.
  std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, 4> ring_;
  std::array<Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView>, 4> views_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
  PixelSize source_;
  PixelSize target_;
  Rotation rotation_ = Rotation::None;
  bool onCpu_ = false;
  std::vector<uint8_t> cpuPicture_;
  size_t index_ = 0;
};
