#include "h264_encoder_mf.h"

#include <codecapi.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "annexb.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr ULONGLONG kStallMs = 1000;  // an encoder that accepts nothing for this long is broken

std::string toUtf8(const wchar_t* text) {
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (size <= 1) return {};
  std::string out(static_cast<size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, &out[0], size, nullptr, nullptr);
  out.pop_back();
  return out;
}

class H264EncoderMf : public VideoEncoder {
 public:
  H264EncoderMf(ComPtr<IMFActivate> activate, bool hardware) : activate_(std::move(activate)), hardware_(hardware) {
    wchar_t* friendly = nullptr;
    UINT32 length = 0;
    if (SUCCEEDED(activate_->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly, &length))) {
      name_ = toUtf8(friendly);
      CoTaskMemFree(friendly);
    }
    if (name_.empty()) name_ = "H.264 encoder";
  }

  ~H264EncoderMf() override {
    if (transform_) {
      transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
      transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
      transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }
    codec_.Reset();
    events_.Reset();
    transform_.Reset();
    activate_->ShutdownObject();
    activate_.Reset();
    manager_.Reset();
  }

  // On failure `step` names what went wrong.
  HRESULT open(ID3D11Device* device, const EncoderConfig& config, const char*& step) {
    config_ = config;
    step = "create";
    HRESULT hr = activate_->ActivateObject(IID_PPV_ARGS(&transform_));
    if (FAILED(hr)) return hr;

    ComPtr<IMFAttributes> attributes;
    if (SUCCEEDED(transform_->GetAttributes(&attributes)) && attributes) {
      UINT32 async = FALSE;
      attributes->GetUINT32(MF_TRANSFORM_ASYNC, &async);
      if (async) {
        step = "unlock";
        hr = attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        if (SUCCEEDED(hr)) hr = transform_.As(&events_);
        if (FAILED(hr)) return hr;
      }
      attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
    }
    if (hardware_) {
      step = "share the GPU";
      UINT token = 0;
      hr = MFCreateDXGIDeviceManager(&token, &manager_);
      if (SUCCEEDED(hr)) hr = manager_->ResetDevice(device, token);
      if (SUCCEEDED(hr)) {
        hr = transform_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager_.Get()));
      }
      if (FAILED(hr)) return hr;
    }
    // Transforms with fixed stream numbers don't implement this; theirs are 0.
    if (FAILED(transform_->GetStreamIDs(1, &inputId_, 1, &outputId_))) inputId_ = outputId_ = 0;

    // Several properties only take effect when set before the media types.
    transform_.As(&codec_);
    setProperty(CODECAPI_AVLowLatencyMode, true, "low latency");
    setProperty(CODECAPI_AVEncCommonRateControlMode, static_cast<UINT32>(eAVEncCommonRateControlMode_CBR), "constant bit rate");
    setProperty(CODECAPI_AVEncCommonMeanBitRate, config.bitrateBps, "bit rate");
    setProperty(CODECAPI_AVEncCommonBufferSize, config.bitrateBps / 8 / 4, "rate buffer");  // bytes: a quarter second
    setProperty(CODECAPI_AVEncMPVDefaultBPictureCount, 0u, "no B-frames");
    setProperty(CODECAPI_AVEncMPVGOPSize, config.fps * 2, "keyframe interval");
    setProperty(CODECAPI_AVEncCommonQualityVsSpeed, 33u, "speed");

    // H.264 encoders want the output type first.
    step = "set the output format";
    hr = setOutputType(eAVEncH264VProfile_High);
    if (FAILED(hr)) hr = setOutputType(eAVEncH264VProfile_Main);
    if (FAILED(hr)) return hr;
    step = "set the input format";
    ComPtr<IMFMediaType> input;
    hr = MFCreateMediaType(&input);
    if (SUCCEEDED(hr)) hr = describePicture(input.Get(), MFVideoFormat_NV12);
    if (SUCCEEDED(hr)) hr = transform_->SetInputType(inputId_, input.Get(), 0);
    if (FAILED(hr)) return hr;
    readSequenceHeader();

    step = "start";
    hr = transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    if (SUCCEEDED(hr)) hr = transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return hr;
  }

  bool isHardware() const override { return hardware_; }
  const std::string& name() const override { return name_; }
  bool busy() const override { return pending_ > 0; }

  bool encode(const EncoderInput& input, uint64_t ptsUs, bool forceKeyframe, std::vector<EncodedPacket>& out) override {
    if (events_ && !waitFor(out, kStallMs, [this] { return wanted_ > 0; })) return report("the encoder stopped accepting pictures", E_FAIL);
    if (failed_) return false;

    ComPtr<IMFSample> sample;
    HRESULT hr = makeSample(input, ptsUs, sample);
    if (FAILED(hr)) return report("couldn't prepare a picture", hr);
    if (forceKeyframe) setProperty(CODECAPI_AVEncVideoForceKeyFrame, 1u, "keyframe on request");
    hr = transform_->ProcessInput(inputId_, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING && !events_) {
      if (!drain(out)) return false;
      hr = transform_->ProcessInput(inputId_, sample.Get(), 0);
    }
    if (FAILED(hr)) return report("the encoder refused a picture", hr);
    ++pending_;
    if (!events_) return drain(out);
    --wanted_;
    // Usually ready within a few milliseconds. A slower picture is collected by the next call.
    waitFor(out, 1000 / config_.fps, [this] { return pending_ == 0; });
    return !failed_;
  }

  bool poll(std::vector<EncodedPacket>& out) override {
    if (events_) pumpEvents(out);
    return !failed_;
  }

 private:
  bool report(const char* what, HRESULT hr) {
    if (!failed_) std::printf("\n[video] %s: %s (0x%08lX)\n", name_.c_str(), what, static_cast<unsigned long>(hr));
    failed_ = true;
    return false;
  }

  void setProperty(const GUID& property, VARIANT& value, const char* what) {
    if (!codec_) return;
    const HRESULT hr = codec_->SetValue(&property, &value);
    if (FAILED(hr) && std::find(refused_.begin(), refused_.end(), what) == refused_.end()) {
      refused_.push_back(what);
      std::printf("[video] %s doesn't support \"%s\" (0x%08lX)\n", name_.c_str(), what, static_cast<unsigned long>(hr));
    }
  }
  void setProperty(const GUID& property, UINT32 number, const char* what) {
    VARIANT value;
    VariantInit(&value);
    value.vt = VT_UI4;
    value.ulVal = number;
    setProperty(property, value, what);
  }
  void setProperty(const GUID& property, bool on, const char* what) {
    VARIANT value;
    VariantInit(&value);
    value.vt = VT_BOOL;
    value.boolVal = on ? VARIANT_TRUE : VARIANT_FALSE;
    setProperty(property, value, what);
  }

  HRESULT describePicture(IMFMediaType* type, const GUID& format) {
    HRESULT hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, format);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(type, MF_MT_FRAME_SIZE, config_.width, config_.height);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type, MF_MT_FRAME_RATE, config_.fps, 1);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    return hr;
  }

  HRESULT setOutputType(UINT32 profile) {
    ComPtr<IMFMediaType> type;
    HRESULT hr = MFCreateMediaType(&type);
    if (SUCCEEDED(hr)) hr = describePicture(type.Get(), MFVideoFormat_H264);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_AVG_BITRATE, config_.bitrateBps);
    // The encoder picks the level from the size, frame rate and bit rate.
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_MPEG2_PROFILE, profile);
    if (SUCCEEDED(hr)) hr = transform_->SetOutputType(outputId_, type.Get(), 0);
    return hr;
  }

  void readSequenceHeader() {
    ComPtr<IMFMediaType> type;
    UINT32 size = 0;
    if (FAILED(transform_->GetOutputCurrentType(outputId_, &type)) || FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size))) return;
    std::vector<uint8_t> header(size);
    if (size && SUCCEEDED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header.data(), size, nullptr))) {
      parameterSets_.set(header.data(), header.size());
    }
  }

  HRESULT makeSample(const EncoderInput& input, uint64_t ptsUs, ComPtr<IMFSample>& sample) {
    ComPtr<IMFMediaBuffer> buffer;
    HRESULT hr;
    if (hardware_) {
      if (!input.texture) return E_INVALIDARG;
      hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), input.texture, 0, FALSE, &buffer);
      ComPtr<IMF2DBuffer> surface;
      DWORD length = 0;
      if (SUCCEEDED(hr)) hr = buffer.As(&surface);
      if (SUCCEEDED(hr)) hr = surface->GetContiguousLength(&length);
      if (SUCCEEDED(hr)) hr = buffer->SetCurrentLength(length);
    } else {
      const size_t expected = static_cast<size_t>(config_.width) * config_.height * 3 / 2;
      if (!input.pixels || input.pixels->size() != expected) return E_INVALIDARG;
      const DWORD length = static_cast<DWORD>(expected);
      BYTE* target = nullptr;
      hr = MFCreateMemoryBuffer(length, &buffer);
      if (SUCCEEDED(hr)) hr = buffer->Lock(&target, nullptr, nullptr);
      if (SUCCEEDED(hr)) {
        std::memcpy(target, input.pixels->data(), length);
        buffer->Unlock();
        hr = buffer->SetCurrentLength(length);
      }
    }
    if (SUCCEEDED(hr)) hr = MFCreateSample(&sample);
    if (SUCCEEDED(hr)) hr = sample->AddBuffer(buffer.Get());
    if (SUCCEEDED(hr)) hr = sample->SetSampleTime(static_cast<LONGLONG>(ptsUs) * 10);
    if (SUCCEEDED(hr)) hr = sample->SetSampleDuration(10'000'000 / config_.fps);
    return hr;
  }

  // Handles the events of a hardware encoder until `done` or the time is up. Returns done().
  template <typename Done>
  bool waitFor(std::vector<EncodedPacket>& out, ULONGLONG timeoutMs, Done done) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
      pumpEvents(out);
      if (failed_ || done()) return !failed_;
      if (GetTickCount64() >= deadline) return false;
      Sleep(1);
    }
  }

  void pumpEvents(std::vector<EncodedPacket>& out) {
    while (!failed_) {
      ComPtr<IMFMediaEvent> event;
      const HRESULT hr = events_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
      if (hr == MF_E_NO_EVENTS_AVAILABLE) return;
      MediaEventType type = MEUnknown;
      if (FAILED(hr) || FAILED(event->GetType(&type))) {
        report("lost contact with the encoder", hr);
        return;
      }
      if (type == METransformNeedInput) {
        ++wanted_;
      } else if (type == METransformHaveOutput) {
        const HRESULT taken = takeOutput(out);
        if (FAILED(taken) && taken != MF_E_TRANSFORM_NEED_MORE_INPUT && taken != MF_E_TRANSFORM_STREAM_CHANGE) {
          report("encoding failed", taken);
        }
      } else if (type == MEError) {
        HRESULT status = E_FAIL;
        event->GetStatus(&status);
        report("encoding failed", status);
      }
    }
  }

  // Takes everything a synchronous encoder has ready.
  bool drain(std::vector<EncodedPacket>& out) {
    for (;;) {
      const HRESULT hr = takeOutput(out);
      if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
      if (FAILED(hr) && hr != MF_E_TRANSFORM_STREAM_CHANGE) return report("encoding failed", hr);
    }
  }

  HRESULT takeOutput(std::vector<EncodedPacket>& out) {
    MFT_OUTPUT_STREAM_INFO info = {};
    HRESULT hr = transform_->GetOutputStreamInfo(outputId_, &info);
    if (FAILED(hr)) return hr;
    ComPtr<IMFSample> sample;
    if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
      ComPtr<IMFMediaBuffer> buffer;
      hr = MFCreateMemoryBuffer(std::max<DWORD>(info.cbSize, 1u << 20), &buffer);
      if (SUCCEEDED(hr)) hr = MFCreateSample(&sample);
      if (SUCCEEDED(hr)) hr = sample->AddBuffer(buffer.Get());
      if (FAILED(hr)) return hr;
    }
    MFT_OUTPUT_DATA_BUFFER output = {};
    output.dwStreamID = outputId_;
    output.pSample = sample.Get();
    DWORD status = 0;
    hr = transform_->ProcessOutput(0, 1, &output, &status);
    if (output.pEvents) output.pEvents->Release();
    if (!sample && output.pSample) sample.Attach(output.pSample);
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
      ComPtr<IMFMediaType> type;
      HRESULT change = transform_->GetOutputAvailableType(outputId_, 0, &type);
      if (SUCCEEDED(change)) change = transform_->SetOutputType(outputId_, type.Get(), 0);
      if (FAILED(change)) return change;
      readSequenceHeader();
      return hr;
    }
    if (FAILED(hr)) return hr;

    ComPtr<IMFMediaBuffer> buffer;
    BYTE* data = nullptr;
    DWORD length = 0;
    hr = sample ? sample->ConvertToContiguousBuffer(&buffer) : E_UNEXPECTED;
    if (SUCCEEDED(hr)) hr = buffer->Lock(&data, nullptr, &length);
    if (FAILED(hr)) return hr;
    EncodedPacket packet;
    packet.data.assign(data, data + length);
    buffer->Unlock();
    LONGLONG time = 0;
    sample->GetSampleTime(&time);
    packet.ptsUs = static_cast<uint64_t>(time / 10);
    packet.keyframe = parameterSets_.prepare(packet.data);
    if (pending_ > 0) --pending_;
    if (packet.keyframe && !parameterSets_.complete()) {
      report("no SPS and PPS in the stream", E_FAIL);
      return E_FAIL;
    }
    if (!packet.data.empty()) out.push_back(std::move(packet));
    return S_OK;
  }

  ComPtr<IMFActivate> activate_;
  const bool hardware_;
  bool failed_ = false;
  std::string name_;
  EncoderConfig config_;
  ComPtr<IMFTransform> transform_;
  ComPtr<IMFMediaEventGenerator> events_;  // only set for asynchronous (hardware) encoders
  ComPtr<ICodecAPI> codec_;
  ComPtr<IMFDXGIDeviceManager> manager_;
  DWORD inputId_ = 0;
  DWORD outputId_ = 0;
  int wanted_ = 0;   // pictures an asynchronous encoder has asked for
  int pending_ = 0;  // pictures submitted but not returned yet
  std::vector<std::string> refused_;
  annexb::ParameterSets parameterSets_;
};

std::vector<ComPtr<IMFActivate>> findEncoders(UINT32 flags, const LUID* adapter) {
  std::vector<ComPtr<IMFActivate>> found;
  ComPtr<IMFAttributes> attributes;
  if (adapter) {
    if (FAILED(MFCreateAttributes(&attributes, 1)) ||
        FAILED(attributes->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const UINT8*>(adapter), sizeof(*adapter)))) {
      return found;
    }
  }
  const MFT_REGISTER_TYPE_INFO output = {MFMediaType_Video, MFVideoFormat_H264};
  IMFActivate** list = nullptr;
  UINT32 count = 0;
  if (FAILED(MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, flags | MFT_ENUM_FLAG_SORTANDFILTER, nullptr, &output, attributes.Get(), &list, &count))) {
    return found;
  }
  for (UINT32 i = 0; i < count; ++i) {
    found.emplace_back();
    found.back().Attach(list[i]);
  }
  CoTaskMemFree(list);
  return found;
}

}  // namespace

std::unique_ptr<VideoEncoder> createH264Encoder(ID3D11Device* device, const EncoderConfig& config, bool allowHardware) {
  // Windows "N" editions come without Media Foundation. The library is loaded on first use, so check before that.
  static const HMODULE library = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!library) {
    std::printf("[video] Windows Media Foundation is missing. On Windows N, install the Media Feature Pack from\n"
                "        Settings > System > Optional features.\n");
    return nullptr;
  }
  static const HRESULT started = MFStartup(MF_VERSION, MFSTARTUP_LITE);  // stays on until the process ends
  if (FAILED(started)) {
    std::printf("[video] Windows Media Foundation failed to start (0x%08lX)\n", static_cast<unsigned long>(started));
    return nullptr;
  }
  const auto attempt = [&](const std::vector<ComPtr<IMFActivate>>& candidates, bool hardware) -> std::unique_ptr<VideoEncoder> {
    for (const ComPtr<IMFActivate>& activate : candidates) {
      auto encoder = std::make_unique<H264EncoderMf>(activate, hardware);
      const char* step = "";
      const HRESULT hr = encoder->open(device, config, step);
      if (SUCCEEDED(hr)) return encoder;
      std::printf("[video] can't use %s: failed to %s (0x%08lX)\n", encoder->name().c_str(), step, static_cast<unsigned long>(hr));
    }
    return nullptr;
  };
  if (allowHardware && device) {
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc = {};
    ComPtr<ID3D11Device> d3d(device);
    if (SUCCEEDED(d3d.As(&dxgiDevice)) && SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc))) {
      if (auto encoder = attempt(findEncoders(MFT_ENUM_FLAG_HARDWARE, &desc.AdapterLuid), true)) return encoder;
    }
  }
  return attempt(findEncoders(MFT_ENUM_FLAG_SYNCMFT, nullptr), false);
}
