#include "capture.h"

#include <d3d10.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

HRESULT DesktopCapturer::open(const DisplayOutput& display) {
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  // Desktop Duplication needs a device on the GPU that owns the display.
  HRESULT hr = E_FAIL;
  for (const UINT extra : {UINT{D3D11_CREATE_DEVICE_VIDEO_SUPPORT}, 0u}) {
    hr = D3D11CreateDevice(display.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                           D3D11_CREATE_DEVICE_BGRA_SUPPORT | extra, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                           device_.ReleaseAndGetAddressOf(), nullptr, context_.ReleaseAndGetAddressOf());
    if (SUCCEEDED(hr)) break;
  }
  if (FAILED(hr)) return hr;
  // Hardware encoders use the device from their own threads.
  ComPtr<ID3D10Multithread> multithread;
  if (SUCCEEDED(device_.As(&multithread))) multithread->SetMultithreadProtected(TRUE);

  hr = display.output->DuplicateOutput(device_.Get(), duplication_.ReleaseAndGetAddressOf());
  if (FAILED(hr)) return hr;

  DXGI_OUTDUPL_DESC desc = {};
  duplication_->GetDesc(&desc);
  switch (desc.Rotation) {
    case DXGI_MODE_ROTATION_ROTATE90: rotation_ = Rotation::Cw90; break;
    case DXGI_MODE_ROTATION_ROTATE180: rotation_ = Rotation::Cw180; break;
    case DXGI_MODE_ROTATION_ROTATE270: rotation_ = Rotation::Cw270; break;
    default: rotation_ = Rotation::None; break;
  }
  return S_OK;
}

CaptureResult DesktopCapturer::acquire(uint32_t timeoutMs, CaptureUpdate& update) {
  update = {};
  DXGI_OUTDUPL_FRAME_INFO info = {};
  ComPtr<IDXGIResource> resource;
  HRESULT hr = duplication_->AcquireNextFrame(timeoutMs, &info, &resource);
  if (hr == DXGI_ERROR_WAIT_TIMEOUT) return CaptureResult::Timeout;
  if (FAILED(hr)) return CaptureResult::Lost;

  if (info.LastPresentTime.QuadPart != 0 || !havePicture_) {
    ComPtr<ID3D11Texture2D> frame;
    hr = resource.As(&frame);
    if (SUCCEEDED(hr) && !desktop_) {
      D3D11_TEXTURE2D_DESC desc = {};
      frame->GetDesc(&desc);
      textureSize_ = {desc.Width, desc.Height};
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      desc.CPUAccessFlags = 0;
      desc.MiscFlags = 0;
      hr = device_->CreateTexture2D(&desc, nullptr, &desktop_);
      if (SUCCEEDED(hr)) hr = device_->CreateTexture2D(&desc, nullptr, &composed_);
    }
    if (FAILED(hr)) {
      duplication_->ReleaseFrame();
      return CaptureResult::Lost;
    }
    // Copy, so Windows gets its frame back before the slower encoding and sending.
    context_->CopyResource(desktop_.Get(), frame.Get());
    havePicture_ = true;
    update.picture = true;
  }
  if (info.PointerShapeBufferSize > 0) {
    readPointerShape(info.PointerShapeBufferSize);
    update.pointerShape = true;
    update.pointer = true;
  }
  if (info.LastMouseUpdateTime.QuadPart != 0) {
    const bool visible = info.PointerPosition.Visible != FALSE;
    // The position is only meaningful while the pointer is on this display.
    const int32_t x = visible ? info.PointerPosition.Position.x : pointerX_;
    const int32_t y = visible ? info.PointerPosition.Position.y : pointerY_;
    update.pointer = update.pointer || visible != pointerVisible_ || x != pointerX_ || y != pointerY_;
    pointerVisible_ = visible;
    pointerX_ = x;
    pointerY_ = y;
  }
  return SUCCEEDED(duplication_->ReleaseFrame()) ? CaptureResult::Ok : CaptureResult::Lost;
}

void DesktopCapturer::readPointerShape(UINT size) {
  std::vector<uint8_t> data(size);
  DXGI_OUTDUPL_POINTER_SHAPE_INFO info = {};
  UINT needed = 0;
  if (FAILED(duplication_->GetFramePointerShape(size, data.data(), &needed, &info))) return;
  CursorFormat format = CursorFormat::Color;
  if (info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) format = CursorFormat::Monochrome;
  if (info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) format = CursorFormat::MaskedColor;
  pointerImage_ = convertCursor(format, info.Width, info.Height, info.Pitch, data);
  pointerImage_.hotX = info.HotSpot.x;
  pointerImage_.hotY = info.HotSpot.y;
}

ID3D11Texture2D* DesktopCapturer::desktopWithPointer() {
  if (!desktop_ || !pointerVisible()) return desktop_.Get();
  const PlacedCursor cursor =
      toTextureSpace(pointerImage_, pointerX_, pointerY_, rotation_, textureSize_.width, textureSize_.height);
  const int32_t left = std::max(cursor.x, 0), top = std::max(cursor.y, 0);
  const int32_t right = std::min(cursor.x + static_cast<int32_t>(cursor.image.width), static_cast<int32_t>(textureSize_.width));
  const int32_t bottom = std::min(cursor.y + static_cast<int32_t>(cursor.image.height), static_cast<int32_t>(textureSize_.height));
  if (left >= right || top >= bottom) return desktop_.Get();
  const uint32_t width = static_cast<uint32_t>(right - left), height = static_cast<uint32_t>(bottom - top);

  if (!pointerStaging_ || pointerStagingSize_.width < width || pointerStagingSize_.height < height) {
    pointerStagingSize_ = {std::max(width, 128u), std::max(height, 128u)};
    D3D11_TEXTURE2D_DESC desc = {};
    desktop_->GetDesc(&desc);
    desc.Width = pointerStagingSize_.width;
    desc.Height = pointerStagingSize_.height;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, pointerStaging_.ReleaseAndGetAddressOf()))) return desktop_.Get();
  }

  // Only the few pixels under the pointer go through the CPU.
  const D3D11_BOX under = {static_cast<UINT>(left), static_cast<UINT>(top), 0, static_cast<UINT>(right), static_cast<UINT>(bottom), 1};
  context_->CopySubresourceRegion(pointerStaging_.Get(), 0, 0, 0, 0, desktop_.Get(), 0, &under);
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(context_->Map(pointerStaging_.Get(), 0, D3D11_MAP_READ_WRITE, 0, &mapped))) return desktop_.Get();
  blendCursor(cursor.image, static_cast<uint32_t>(left - cursor.x), static_cast<uint32_t>(top - cursor.y),
              static_cast<uint8_t*>(mapped.pData), mapped.RowPitch, width, height);
  context_->Unmap(pointerStaging_.Get(), 0);
  context_->CopyResource(composed_.Get(), desktop_.Get());
  const D3D11_BOX block = {0, 0, 0, width, height, 1};
  context_->CopySubresourceRegion(composed_.Get(), 0, static_cast<UINT>(left), static_cast<UINT>(top), 0,
                                  pointerStaging_.Get(), 0, &block);
  return composed_.Get();
}
