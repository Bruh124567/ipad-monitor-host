#include "video_processor.h"

#include <cstdio>
#include <cstring>

#include "nv12_convert.h"

using Microsoft::WRL::ComPtr;

HRESULT VideoProcessor::open(ID3D11Device* device, PixelSize source, PixelSize target, Rotation rotation, uint32_t fps) {
  device_ = device;
  target_ = target;
  index_ = 0;
  device->GetImmediateContext(context_.ReleaseAndGetAddressOf());
  HRESULT hr = device_.As(&videoDevice_);
  if (SUCCEEDED(hr)) hr = context_.As(&videoContext_);
  if (FAILED(hr)) return hr;

  D3D11_VIDEO_PROCESSOR_CONTENT_DESC content = {};
  content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  content.InputFrameRate = {fps, 1};
  content.InputWidth = source.width;
  content.InputHeight = source.height;
  content.OutputFrameRate = {fps, 1};
  content.OutputWidth = target.width;
  content.OutputHeight = target.height;
  content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
  hr = videoDevice_->CreateVideoProcessorEnumerator(&content, enumerator_.ReleaseAndGetAddressOf());
  if (SUCCEEDED(hr)) hr = videoDevice_->CreateVideoProcessor(enumerator_.Get(), 0, processor_.ReleaseAndGetAddressOf());
  if (FAILED(hr)) return hr;

  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = target.width;
  desc.Height = target.height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_NV12;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  UINT support = 0;
  if (SUCCEEDED(device->CheckFormatSupport(DXGI_FORMAT_NV12, &support)) && (support & D3D11_FORMAT_SUPPORT_VIDEO_ENCODER)) {
    desc.BindFlags |= D3D11_BIND_VIDEO_ENCODER;
  }
  for (size_t i = 0; i < ring_.size(); ++i) {
    hr = device->CreateTexture2D(&desc, nullptr, ring_[i].ReleaseAndGetAddressOf());
    if (FAILED(hr) && desc.BindFlags != D3D11_BIND_RENDER_TARGET) {
      desc.BindFlags = D3D11_BIND_RENDER_TARGET;
      hr = device->CreateTexture2D(&desc, nullptr, ring_[i].ReleaseAndGetAddressOf());
    }
    if (FAILED(hr)) return hr;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view = {};
    view.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    hr = videoDevice_->CreateVideoProcessorOutputView(ring_[i].Get(), enumerator_.Get(), &view, views_[i].ReleaseAndGetAddressOf());
    if (FAILED(hr)) return hr;
  }

  // Windows desktops are full-range sRGB; PROTOCOL.md promises BT.709 video range.
  videoContext_->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  videoContext_->VideoProcessorSetOutputColorSpace1(processor_.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
  // No vendor "enhancements" such as denoising or sharpening.
  videoContext_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
  videoContext_->VideoProcessorSetStreamFrameFormat(processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  if (rotation != Rotation::None) {
    D3D11_VIDEO_PROCESSOR_CAPS caps = {};
    if (SUCCEEDED(enumerator_->GetVideoProcessorCaps(&caps)) && (caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION)) {
      const D3D11_VIDEO_PROCESSOR_ROTATION turn = rotation == Rotation::Cw90    ? D3D11_VIDEO_PROCESSOR_ROTATION_90
                                                  : rotation == Rotation::Cw180 ? D3D11_VIDEO_PROCESSOR_ROTATION_180
                                                                                : D3D11_VIDEO_PROCESSOR_ROTATION_270;
      videoContext_->VideoProcessorSetStreamRotation(processor_.Get(), 0, TRUE, turn);
    } else {
      std::printf("[video] this GPU can't rotate video, so the rotated display will look wrong on the iPad\n");
    }
  }
  return S_OK;
}

void VideoProcessor::openOnCpu(ID3D11Device* device, PixelSize source, PixelSize target, Rotation rotation) {
  device_ = device;
  device->GetImmediateContext(context_.ReleaseAndGetAddressOf());
  source_ = source;
  target_ = target;
  rotation_ = rotation;
  onCpu_ = true;
  ring_ = {};
  index_ = 0;
}

HRESULT VideoProcessor::convert(ID3D11Texture2D* bgra) {
  if (onCpu_) {
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    const HRESULT hr = readTexture(bgra, mapped);
    if (FAILED(hr)) return hr;
    bgraToNv12(static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch, source_, rotation_, target_, cpuPicture_);
    context_->Unmap(staging_.Get(), 0);
    return S_OK;
  }
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc = {};
  desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
  ComPtr<ID3D11VideoProcessorInputView> input;
  HRESULT hr = videoDevice_->CreateVideoProcessorInputView(bgra, enumerator_.Get(), &desc, &input);
  if (FAILED(hr)) return hr;
  D3D11_VIDEO_PROCESSOR_STREAM stream = {};
  stream.Enable = TRUE;
  stream.pInputSurface = input.Get();
  const size_t next = (index_ + 1) % ring_.size();
  hr = videoContext_->VideoProcessorBlt(processor_.Get(), views_[next].Get(), 0, 1, &stream);
  if (SUCCEEDED(hr)) index_ = next;
  return hr;
}

// Copies `texture` to the staging texture and maps that. The caller unmaps it.
HRESULT VideoProcessor::readTexture(ID3D11Texture2D* texture, D3D11_MAPPED_SUBRESOURCE& mapped) {
  if (!staging_) {
    D3D11_TEXTURE2D_DESC desc = {};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    const HRESULT hr = device_->CreateTexture2D(&desc, nullptr, &staging_);
    if (FAILED(hr)) return hr;
  }
  context_->CopyResource(staging_.Get(), texture);
  return context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped);
}

HRESULT VideoProcessor::readBack(std::vector<uint8_t>& nv12) {
  if (onCpu_) {
    nv12 = cpuPicture_;
    return S_OK;
  }
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const HRESULT hr = readTexture(current(), mapped);
  if (FAILED(hr)) return hr;
  const size_t width = target_.width, rows = target_.height + target_.height / 2;
  nv12.resize(width * rows);
  for (size_t y = 0; y < rows; ++y) {
    std::memcpy(&nv12[y * width], static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch, width);
  }
  context_->Unmap(staging_.Get(), 0);
  return S_OK;
}
