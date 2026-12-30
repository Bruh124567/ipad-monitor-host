// Captures one display with DXGI Desktop Duplication.
#pragma once

#include <winsock2.h>
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

#include "cursor_image.h"
#include "stream_size.h"
#include "virtual_monitor.h"

enum class CaptureResult {
  Ok,
  Timeout,  // nothing changed
  Lost,     // lock screen, UAC prompt, display change or GPU reset: open a new capturer
};

struct CaptureUpdate {
  bool picture = false;       // desktop() has new content
  bool pointer = false;       // the pointer moved, appeared, disappeared or changed shape
  bool pointerShape = false;  // pointerImage() changed
};

class DesktopCapturer {
 public:
  // Creates a Direct3D device on the display's own GPU and starts duplicating the display.
  HRESULT open(const DisplayOutput& display);
  CaptureResult acquire(uint32_t timeoutMs, CaptureUpdate& update);

  ID3D11Device* device() const { return device_.Get(); }
  // Known once the first picture has arrived.
  PixelSize textureSize() const { return textureSize_; }
  Rotation rotation() const { return rotation_; }

  // The newest picture, without the pointer. Not rotated.
  ID3D11Texture2D* desktop() const { return desktop_.Get(); }
  // The newest picture with the pointer drawn in.
  ID3D11Texture2D* desktopWithPointer();

  bool pointerVisible() const { return pointerVisible_ && !pointerImage_.bgra.empty(); }
  int32_t pointerX() const { return pointerX_; }
  int32_t pointerY() const { return pointerY_; }
  const CursorImage& pointerImage() const { return pointerImage_; }

 private:
  void readPointerShape(UINT size);

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> desktop_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> composed_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> pointerStaging_;
  PixelSize textureSize_;
  PixelSize pointerStagingSize_;
  Rotation rotation_ = Rotation::None;
  bool havePicture_ = false;
  bool pointerVisible_ = false;
  int32_t pointerX_ = 0;
  int32_t pointerY_ = 0;
  CursorImage pointerImage_;
};
