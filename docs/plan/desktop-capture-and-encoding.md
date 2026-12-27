# Desktop Capture and H.264 Video Encoding Plan

## Goal Description

Replace the host's synthetic raw BGRA test-pattern streamer with a live Windows desktop capture, GPU-accelerated H.264 encoding, and low-latency cursor pipeline transmitted over the existing `usbmuxd` USB TCP tunnel to the iPad companion app.

### Summary of Aligned Decisions

| Area | Decision |
| :--- | :--- |
| Capture backend | DXGI Desktop Duplication (`IDXGIOutputDuplication`) in `ipad_host.exe` (user mode, zero driver IPC) |
| Virtual monitor lifecycle | Auto-create `IpadMonitorIdd` monitor on iPad connect (using `Hello` resolution, CLI-overridable) and auto-remove on disconnect; reuse pre-existing monitor without removing it |
| Codec & abstraction | H.264 (AVC) first behind a `VideoEncoder` interface (leaves room for HEVC later) |
| Encoder backend | Windows Media Foundation H.264 MFT with `IMFDXGIDeviceManager` (zero-copy D3D11 textures) + automatic fallback to MF software H.264 MFT |
| Wire protocol | Keep `kVersion = 1`; add `kFrameH264 = 2` (metadata header + Annex-B bitstream with SPS/PPS on every IDR), `kRequestKeyframe = 7`, and a `kCursor = 5` channel |
| Resolution & FPS | Default to iPad native resolution from `Hello` (aligned to even pixels, clamped to driver/H.264 Level 5.2 limits) and iPad max FPS capped at 60 fps; overridable via CLI |
| Cursor handling | Send cursor position and shape separately on `kCursor` for low-latency local rendering on the iPad (with `shapeId` caching) |
| Static desktop behavior | Event-driven encoding on dirty frames + low-rate heartbeat repeat (1–2 fps) when static, plus immediate IDR on `kRequestKeyframe` |
| Rate control | Low-latency CBR via MF rate control, default `20 Mbps` (overridable via `--bitrate`) |
| Diagnostics | Keep `--test-pattern` (raw BGRA) and add `--monitor <virtual\|primary\|index>` defaulting to `virtual` |

---

## Architecture Overview

```mermaid
flowchart LR
    subgraph OS["Windows Display Stack"]
        Idd["IpadMonitorIdd (IddCx 1.4)"]
        Dwm["Windows DWM / Desktop"]
        Gpu["DXGI / D3D11 Adapter"]
    end

    subgraph Host["ipad_host.exe (C++17)"]
        VMon["VirtualMonitorManager\n(IOCTL_IPADMON_*)"]
        Cap["DesktopCapturer\n(IDXGIOutputDuplication)"]
        Conv["VideoProcessor\n(ID3D11VideoProcessor:\nBGRA → NV12)"]
        Enc["H264EncoderMft\n(VideoEncoder interface;\nHW zero-copy / SW fallback)"]
        Sess["Session\n(sendMu_ / framing)"]
    end

    subgraph iPad["iPad Companion App (TCP :7878)"]
        VT["VideoToolbox H.264 Decoder"]
        Cur["Local Cursor Overlay"]
    end

    VMon -->|"add / status / remove"| Idd
    Idd --> Dwm
    Dwm --> Gpu
    Gpu -->|"AcquireNextFrame"| Cap
    Cap -->|"BGRA ID3D11Texture2D\n(immediate copy + ReleaseFrame)"| Conv
    Cap -->|"PointerPosition +\nPointerShape (shapeId)"| Sess
    Conv -->|"NV12 ring buffer\n(2-3 textures)"| Enc
    Enc -->|"Annex-B H.264 NALs\n(SPS/PPS on IDR)"| Sess
    Sess -->|"kVideo / kFrameH264"| VT
    Sess -->|"kCursor / Position & Shape"| Cur
    VT -.->|"kControl / kRequestKeyframe"| Sess
```

---

## User Review Required

> [!IMPORTANT]
> **Companion iPad app & protocol sync:** This repository contains only the Windows host. End-to-end testing of live video requires matching updates in the iPad Monitor app:
> 1. Advertise `kFeatureH264` (`1 << 3`) and `kFeatureCursor` (`1 << 4`) in `Hello.flags`.
> 2. Decode `kVideo / kFrameH264` (Annex-B with SPS/PPS on every IDR) via `VideoToolbox`.
> 3. Render `kCursor / kCursorPosition` and `kCursor / kCursorShape` locally as an overlay.
> 4. Send `kControl / kRequestKeyframe` on decoder errors, app foregrounding, or missed frames.
>
> **Graceful fallback:** Because `kFeatureH264` is negotiated via `effectiveFlags = iPadPrefs & pcFlags`, connecting an older iPad app that does not advertise `kFeatureH264` will log a clear message (and can optionally fall back to `--test-pattern` if requested, rather than sending undecodable H.264 bytes).

> [!IMPORTANT]
> **Windows "Extend desktop" topology:** When `IOCTL_IPADMON_ADD_MONITOR` adds a brand-new `IpadMonitorIdd` monitor, Windows defaults to either extending onto it (if previously remembered) or leaving it disconnected until configured in **Settings > System > Display**. Because `EDID` uses a fresh incrementing `serial_` in `driver/src/Driver.cpp` (line 225), Windows treats each newly added monitor as a new device and may not automatically attach it to the desktop on every machine. The host will poll DXGI outputs for up to a few seconds and print a clear instruction if the virtual monitor isn't attached yet. We can optionally add `SetDisplayConfig` auto-extend as a follow-up (see Open Questions below).

> [!WARNING]
> **Graceful shutdown & `ExitProcess(0)`:** Currently `keyLoop()` in [src/main.cpp](../../src/main.cpp#L223) exits via `ExitProcess(0)` on `q`, which skips destructors and would leak an auto-created virtual monitor. We must replace `ExitProcess(0)` with a shared shutdown flag + `SetConsoleCtrlHandler` so Ctrl+C, console close, and `q` all cleanly remove any host-owned virtual monitor before exiting.

---

## Open Questions

> [!NOTE]
> These minor details are safe to confirm before or during review and have sensible defaults proposed in this plan:
> 1. **Auto-extend topology:** Should we call `SetDisplayConfig(..., SDC_TOPOLOGY_EXTEND | SDC_APPLY)` automatically if the newly added virtual monitor does not show up as an active DXGI output within ~2 seconds, or only log instructions for the user to extend it manually? *(Proposed default: log instructions first, avoid mutating global multi-monitor topology unexpectedly.)*
> 2. **Monochrome XOR cursor:** Windows' I-beam text cursor (`DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME`) relies on XOR inversion. Converting it to plain BGRA with black/white outline works everywhere, or we can include a `flags` bit / separate `mono` flag if the iPad app wants true inversion blending. *(Proposed default: convert monochrome/masked-color shapes to straight BGRA on the host so the iPad only renders one bitmap format, with visible black/white edge fallback for XOR-only pixels.)*
> 3. **Audio/Touch/Overlay feature bits:** Confirm that `kFeatureH264 = 1 << 3` and `kFeatureCursor = 1 << 4` don't collide with any feature bits already allocated in the iPad app's copy of `PROTOCOL.md`.

---

## Proposed Changes

Components are ordered bottom-up (protocol → driver control → capture → color conversion → encoding → session/CLI → build).

---

### Wire Protocol

#### [MODIFY] [src/protocol.h](../../src/protocol.h)

Extend the v1 protocol compatibly without changing `kHeaderSize = 20` or `kVersion = 1`:

```cpp
enum Channel : uint8_t {
  kControl = 0,
  kVideo = 1,
  kAudio = 2,
  kTouch = 3,
  kTelemetry = 4,
  kCursor = 5,
};

enum ControlType : uint16_t {
  kHello = 1,
  kHelloAck = 2,
  kSettingsUpdate = 3,
  kPing = 4,
  kPong = 5,
  kBye = 6,
  kRequestKeyframe = 7,  // empty payload (iPad -> PC)
};

enum VideoType : uint16_t {
  kFrameRawBgra = 1,
  kFrameH264 = 2,
};

enum CursorType : uint16_t {
  kCursorPosition = 1,
  kCursorShape = 2,
};

enum Feature : uint16_t {
  kFeatureTouch = 1 << 0,
  kFeatureAudio = 1 << 1,
  kFeatureOverlay = 1 << 2,
  kFeatureH264 = 1 << 3,
  kFeatureCursor = 1 << 4,
};

enum VideoFrameFlag : uint32_t {
  kVideoFlagKeyframe = 1u << 0,  // Annex-B buffer starts with SPS + PPS + IDR
};
```

**New payload layouts (all little-endian):**

| Channel / Type | Payload |
| :--- | :--- |
| `kVideo / kFrameH264` | `u32 width`, `u32 height`, `u32 flags` (`kVideoFlagKeyframe`), followed by raw Annex-B H.264 bytes (`00 00 00 01` start codes) |
| `kCursor / kCursorPosition` | `i32 x`, `i32 y` (output-relative pixels), `u32 shapeId`, `u8 visible` (`0`/`1`), `u8[3] reserved` |
| `kCursor / kCursorShape` | `u32 shapeId`, `u32 width`, `u32 height`, `i32 hotX`, `i32 hotY`, followed by `width * height * 4` straight BGRA bytes |
| `kControl / kRequestKeyframe` | Empty payload (0 bytes) |

Add `encodeH264Header`, `encodeCursorPosition`, and `encodeCursorShape` helpers using `proto::Writer`.

---

### Virtual Monitor Lifecycle

#### [NEW] `src/virtual_monitor.h`
#### [NEW] `src/virtual_monitor.cpp`

Talk directly to `IpadMonitorIdd` via `kIpadMonInterface` and the existing IOCTLs in [common/ipad_idd_ioctl.h](../../common/ipad_idd_ioctl.h) (avoiding child-process spawn overhead on connect/disconnect):

- `struct VirtualMonitorMode { uint32_t width; uint32_t height; uint32_t refreshHz; };`
- `computeTargetMode(hello, cliOverride)`:
  - Width/height default to `hello.width` / `hello.height` (or CLI override if explicitly set).
  - Clamp to even pixels (`& ~1u`) and intersection of driver bounds (`320..7680` × `240..4320`, `driver/src/Driver.cpp`) and H.264 Level 5.2 pixel budget (e.g., max `4096×2160` area / `36,864` macroblocks per frame).
  - Refresh rate defaults to `std::min<uint32_t>(hello.fps ? hello.fps : 60, 60)`, clamped to driver bounds (`24..144`).
- `VirtualMonitorManager`:
  - `queryStatus(IpadMonStatus& out)` — calls `IOCTL_IPADMON_GET_STATUS`.
  - `ensureMonitor(const VirtualMonitorMode& mode)`:
    - If `monitorPresent == 1`: reuse it, keep `owned_ = false`, log its active resolution (warn if it differs from requested mode).
    - If `monitorPresent == 0`: call `IOCTL_IPADMON_ADD_MONITOR` with `mode`, set `owned_ = true`.
  - `releaseIfOwned()` / destructor:
    - Calls `IOCTL_IPADMON_REMOVE_MONITOR` only if `owned_ == true`, then clears `owned_`.
- Output matching helper `findDxgiOutput(...)`:
  - Enumerates DXGI adapters and attached outputs (`EnumAdapters1` → `EnumOutputs`).
  - For `--monitor virtual`: uses `QueryDisplayConfig` / `DisplayConfigGetDeviceInfo` (`DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME` + `DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME`) to match the GDI device name (`DXGI_OUTPUT_DESC::DeviceName`) belonging to `IpadMonitorIdd` (`edidManufactureId` for `"IPM"` and `edidProductCodeId == 0x0001`, or `monitorFriendlyDeviceName == L"iPad Monitor"`).
  - For `--monitor primary`: selects the output whose `DesktopCoordinates` contain `(0, 0)`.
  - For `--monitor <index>`: selects the Nth attached desktop output.
  - Polls up to `5 s` (every `200 ms`) right after `ensureMonitor` creates a monitor, logging actionable instructions if Windows hasn't extended onto the display yet.

---

### Desktop Capture (DXGI Desktop Duplication)

#### [NEW] `src/capture.h`
#### [NEW] `src/capture.cpp`

Encapsulates D3D11 device creation (bound to the **exact DXGI adapter** owning the target output so hybrid-GPU laptops work properly) and `IDXGIOutputDuplication`:

- **Device setup:**
  - `D3D11CreateDevice` with `D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT`, plus `ID3D10Multithread::SetMultithreadProtected(TRUE)` so the D3D11 device can be safely shared with `IMFDXGIDeviceManager`.
  - `output.As<IDXGIOutput1>()` → `DuplicateOutput(device, &dupl_)`.
- **Frame acquisition (`acquireFrame(uint32_t timeoutMs, CapturedFrame& out)`):**
  - Returns `AcquireResult::{NewFrame, Timeout, AccessLost, Error}`.
  - Handles `DXGI_ERROR_WAIT_TIMEOUT` cleanly (returns `Timeout` so caller can check heartbeat / cursor / shutdown).
  - Handles `DXGI_ERROR_ACCESS_LOST` / `DXGI_ERROR_INVALID_CALL` (returns `AccessLost` so caller reinitializes duplication with backoff on UAC/mode-change/lock-screen).
  - On `S_OK`:
    - Checks `frameInfo.LastPresentTime.QuadPart > 0` (image updated) vs metadata-only (cursor-only update).
    - If `LastPresentTime > 0`: copies the acquired GPU `ID3D11Texture2D` via `CopyResource` (or `CopySubresourceRegion`) into a **host-owned BGRA texture** (or feeds directly into `VideoProcessor` in the same call) and **immediately calls `dupl_->ReleaseFrame()`** so DWM and blocking TCP writes never stall each other.
    - Reads `frameInfo.PointerPosition` (`Visible`, `Position.x`, `Position.y`).
    - If `frameInfo.PointerShapeBufferSize > 0`: calls `GetFramePointerShape`, increments `shapeId_`, and converts `MONOCHROME` / `COLOR` / `MASKED_COLOR` into a straight 32-bpp BGRA bitmap + `(hotX, hotY)`.
    - **Monochrome conversion rule:** For `DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME` (`shapeHeight = h * 2`), AND=0/XOR=0 → opaque black, AND=0/XOR=1 → opaque white, AND=1/XOR=0 → transparent, AND=1/XOR=1 (invert) → opaque white with 1-px black halo/contrast fallback (or semi-visible gray/white; documented as open question above).
    - **Masked color conversion rule:** mask byte `0x00` → alpha `0xFF`, mask byte `0xFF` → alpha `0x00` (transparent) or white/black fallback when XORed on non-zero RGB.
- **Rotation handling:**
  - Read `DXGI_OUTPUT_DESC::Rotation`; if rotated (`90`/`180`/`270`), log a warning initially (or handle in `ID3D11VideoProcessor` later via `VideoProcessorSetStreamRotation`).
- **DPI awareness:**
  - Call `SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)` early in `main()` so DXGI reports physical pixel dimensions rather than scaled logical pixels.

---

### GPU Color Conversion (BGRA → NV12)

#### [NEW] `src/video_processor.h`
#### [NEW] `src/video_processor.cpp`

Uses `ID3D11VideoDevice` / `ID3D11VideoContext` / `ID3D11VideoProcessor` to convert the captured `DXGI_FORMAT_B8G8R8A8_UNORM` texture into a ring of `2–3` `DXGI_FORMAT_NV12` textures (`D3D11_BIND_RENDER_TARGET | D3D11_BIND_VIDEO_ENCODER` or standard `D3D11_BIND_RENDER_TARGET` for MF compatibility, verified via `CheckFormatSupport`):

- Configures BT.709 color space (`ID3D11VideoProcessorEnumerator`, `VideoProcessorSetStreamColorSpace1` / `VideoProcessorSetOutputColorSpace1` using `DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709` → `DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709` matching H.264 VUI defaults so colors match Windows accurately on iPad!).
- If the capture texture dimensions differ from the encoded target dimensions (e.g., user ran `--width/--height` override or reused an existing monitor with a different size), `ID3D11VideoProcessor` handles GPU scaling cleanly in the same single pass.
- Provides `convert(ID3D11Texture2D* bgraSrc, ID3D11Texture2D** nv12Out)` and tracks the **last converted NV12 texture** so static heartbeat repeats don't even re-run color conversion!
- For software MFT fallback: maintains a `D3D11_USAGE_STAGING` NV12 texture to copy into system memory (`IMFMediaBuffer`) only when `encoder->isHardware() == false`.

---

### H.264 Video Encoder Abstraction & Media Foundation MFT

#### [NEW] `src/video_encoder.h`
#### [NEW] `src/h264_encoder_mf.h`
#### [NEW] `src/h264_encoder_mf.cpp`

Define a codec-agnostic interface so HEVC or NVENC can be plugged in later without touching `Session`:

```cpp
struct EncodedPacket {
  std::vector<uint8_t> data;  // Annex-B NAL units (SPS+PPS prepended on IDR)
  uint64_t ptsUs = 0;
  bool keyframe = false;
};

struct EncoderConfig {
  uint32_t width = 1920;
  uint32_t height = 1080;
  uint32_t fps = 60;
  uint32_t bitrateBps = 20u * 1000u * 1000u;
  uint32_t gopFrames = 120;  // 2 s at 60 fps
};

class VideoEncoder {
 public:
  virtual ~VideoEncoder() = default;
  virtual bool isHardware() const = 0;
  virtual const char* name() const = 0;
  virtual bool encode(ID3D11Texture2D* nv12Texture, uint64_t ptsUs, bool forceKeyframe,
                      std::vector<EncodedPacket>& outPackets) = 0;
  virtual void flush(std::vector<EncodedPacket>& outPackets) = 0;
};
```

**`H264EncoderMf` implementation details:**

1. **Initialization & fallback order:**
   - Calls `MFStartup(MF_VERSION, MFSTARTUP_LITE)` (RAII scoped).
   - Creates `IMFDXGIDeviceManager` via `MFCreateDXGIDeviceManager` and calls `ResetDevice(d3dDevice, resetToken)`.
   - Enumerates H.264 encoders via `MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, ..., nullptr, &outInfo, &activates, &count)`:
     - Pass 1: `MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER` (preferring an encoder matching our `IDXGIAdapter` LUID if multiple exist).
     - Pass 2 (fallback): `MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER` (e.g., `CLSID_CMSH264EncoderMFT`).
   - For async hardware MFTs: sets `MF_TRANSFORM_ASYNC_UNLOCK = TRUE` in `IMFAttributes`, calls `ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, deviceManager)`, and tracks `IMFMediaEventGenerator`.
   - Sets output type **before** input type (required by H.264 MFTs):
     - `MFVideoFormat_H264`, `MF_MT_AVG_BITRATE = cfg.bitrateBps`, `MF_MT_INTERLACE_MODE = MFVideoInterlace_Progressive`, `MF_MT_FRAME_SIZE`, `MF_MT_FRAME_RATE = (fps, 1)`, `MF_MT_PIXEL_ASPECT_RATIO = (1, 1)`, `MF_MT_MPEG2_PROFILE = eAVEncH264VProfile_Main` (or `High` if supported), `MF_MT_MPEG2_LEVEL = eAVEncH264VLevel5_2` (let MFT lower if resolution allows).
   - Sets input type:
     - `MFVideoFormat_NV12`, matching size, frame rate, progressive, `MF_MT_VIDEO_PRIMARIES = MFVideoPrimaries_BT709`, `MF_MT_TRANSFER_FUNCTION = MFVideoTransFunc_709`, `MF_MT_YUV_MATRIX = MFVideoTransferMatrix_BT709`.
   - Configures `ICodecAPI` (best-effort `SetValue`, logging unsupported properties without failing init):
     - `CODECAPI_AVLowLatencyMode = VARIANT_TRUE`
     - `CODECAPI_AVEncCommonRateControlMode = eAVEncCommonRateControlMode_CBR`
     - `CODECAPI_AVEncCommonMeanBitRate = cfg.bitrateBps`
     - `CODECAPI_AVEncMPVDefaultBPictureCount = 0`
     - `CODECAPI_AVEncMPVGOPSize = cfg.gopFrames`
     - `CODECAPI_AVEncCommonBufferSize = cfg.bitrateBps / 4` (tight VBV buffer for low latency)
     - `CODECAPI_AVEncCommonQualityVsSpeed = 33`
   - Calls `MFT_MESSAGE_NOTIFY_BEGIN_STREAMING` and `MFT_MESSAGE_NOTIFY_START_OF_STREAM`.

2. **SPS/PPS caching & guaranteed IDR prefix:**
   - Queries `MF_MT_MPEG_SEQUENCE_HEADER` from the negotiated output `IMFMediaType` and stores it in `spsPps_`.
   - On every output sample, scans Annex-B NAL unit types: updates `spsPps_` if type `7` (SPS) or `8` (PPS) appears, detects IDR (`5`) or `MFSampleExtension_CleanPoint`.
   - If a packet is a keyframe and does **not** already start with SPS+PPS, prepends `spsPps_` so the iPad `VideoToolbox` decoder can always start/recover cleanly from any IDR packet.

3. **Frame submission:**
   - **Hardware zero-copy path:** Wraps `nv12Texture` directly with `MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), nv12Texture, 0, FALSE, &buf)`.
   - **Software fallback path:** Copies `nv12Texture` into a staging NV12 texture, maps it, packs tightly-strided Y+UV planes into an `IMFMediaBuffer` via `MFCreateMemoryBuffer`.
   - When `forceKeyframe == true`, sets `CODECAPI_AVEncVideoForceKeyFrame = 1` on `ICodecAPI` right before `ProcessInput`.
   - Sets sample time (`ptsUs * 10` in 100-ns units) and duration (`10'000'000 / fps`).
   - Drains all ready output samples (handling `MF_E_TRANSFORM_NEED_MORE_INPUT` / `MF_E_TRANSFORM_STREAM_CHANGE` — on stream change, re-reads output type and refreshes `spsPps_`).

---

### Session Integration, CLI & Graceful Shutdown

#### [MODIFY] [src/main.cpp](../../src/main.cpp)

1. **Expanded `Config` & CLI flags:**
   - `--width <N>` / `--height <N>` (optional; `0` = auto from `Hello`)
   - `--fps <N>` (optional; `0` = auto from `Hello`, capped at `60`)
   - `--bitrate <Mbps>` (default `20`, range `2..100`)
   - `--monitor <virtual|primary|index>` (default `virtual`)
   - `--test-pattern` (preserves legacy raw BGRA test streamer without requiring an active virtual monitor or capture)
2. **Feature negotiation in `Session::run()`:**
   - Advertise `kAllFeatures` including `kFeatureH264` and `kFeatureCursor`.
   - Compute capture/encode mode from `hello` + `cfg_` and send it in `kHelloAck`.
   - Handle `kControl / kRequestKeyframe` in receiver loop → sets `forceKeyframe_.store(true)`.
3. **Streaming loop (`captureAndEncodeLoop`):**
   - If `cfg_.testPattern` or `!(effectiveFlags() & kFeatureH264)`: run existing `senderLoop()` (log a clear warning if the iPad didn't advertise `kFeatureH264`).
   - Otherwise:
     1. If `cfg_.monitorMode == "virtual"`: call `VirtualMonitorManager::ensureMonitor(targetMode)` (and `releaseIfOwned()` via scope guard on session exit or process shutdown).
     2. Find DXGI output (`findDxgiOutput`).
     3. Initialize `DesktopCapturer`, `VideoProcessor`, and `H264EncoderMf`.
     4. Loop while `running_ && !g_shutdown`:
        - Send keepalive `kPing` every 2 seconds.
        - Call `capturer.acquireFrame(timeoutMs)` where `timeoutMs` is clamped to the remaining time until the next heartbeat (~500 ms for 2 fps static heartbeat; or `16 ms` when actively streaming so cursor/shutdown stays snappy).
        - On `NewFrame` with cursor change: send `kCursorShape` (if `shapeChanged` and cursor feature enabled) and `kCursorPosition` (if position/visibility/shapeId changed and cursor feature enabled).
        - On `NewFrame` with updated image: run `videoProcessor.convert(...)`, encode via `encoder->encode(nv12, ptsUs, forceKf, packets)`, send each packet as `kVideo / kFrameH264`.
        - On `Timeout`: if `hasLastFrame` and `now - lastEncodedUs >= kHeartbeatIntervalUs` (e.g., `500'000` µs = 2 fps, or `forceKeyframe_` is pending), re-encode `lastNv12` with `forceKeyframe_.exchange(false)` and send.
        - On `AccessLost`: reset `DesktopCapturer` (re-enumerate output if needed), retry after `150 ms`, and set `forceKeyframe_ = true` for the next frame.
     5. Keep console telemetry line showing battery, charging, drawn fps, encoded fps, bitrate Mbps, HW/SW encoder tag, and RTT ms.
4. **Graceful shutdown:**
   - Replace `ExitProcess(0)` in `keyLoop()` with `g_shutdown = true` + wake active session via `shutdown(sock_, SD_BOTH)`.
   - Add `SetConsoleCtrlHandler` for `CTRL_C_EVENT`, `CTRL_CLOSE_EVENT`, `CTRL_BREAK_EVENT`.
   - Call `SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)` and `CoInitializeEx(nullptr, COINIT_MULTITHREADED)` on startup.

---

### Build & CI Configuration

#### [MODIFY] [CMakeLists.txt](../../CMakeLists.txt)

Keep `host_startup` and `startup_tests` untouched (zero GPU/MF dependencies required for CI unit tests). Add the new sources and system libraries to `ipad_host`:

```cmake
add_executable(ipad_host
  src/main.cpp
  src/usbmux.cpp
  src/virtual_monitor.cpp
  src/capture.cpp
  src/video_processor.cpp
  src/h264_encoder_mf.cpp
)
target_include_directories(ipad_host PRIVATE common)
target_link_libraries(ipad_host PRIVATE
  host_startup
  ws2_32
  winmm
  d3d11
  dxgi
  mfplat
  mfuuid
  mf
  wmcodecdspuuid
  ole32
)
```

---

### Documentation

#### [MODIFY] [README.md](../../README.md)
#### [MODIFY] [DRIVER.md](../../DRIVER.md)

- Document the new CLI flags (`--bitrate`, `--monitor`, `--test-pattern`), automatic virtual monitor lifecycle, Windows "Extend desktop" note, and the updated protocol channels/messages.
- Note that `driver/` itself requires **no code changes** for capture.

---

## Verification Plan

### Automated Tests & CI Build (Windows x64)

Existing startup unit/integration tests remain valid and must stay green with `/W4` warning-free:

```powershell
cmake -B build -G "Visual Studio 18 2026" -A x64 -DBUILD_TESTING=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Add lightweight host unit tests (no GPU or driver required) if desired as a follow-up for:
- `proto` encoding/decoding of `kFrameH264`, `kCursorPosition`, `kCursorShape`, and `kRequestKeyframe`.
- `computeTargetMode` even-pixel alignment, H.264 Level 5.2 clamping, and CLI override precedence.
- Annex-B NAL scanner / SPS+PPS prepending helper on synthetic byte buffers.

Because this development workspace is macOS, full compilation and `ctest` verification run on Windows x64 or via the existing GitHub Actions workflow (`.github/workflows/windows.yml`).

### Manual Verification (Windows x64 + iPad)

1. **Test-pattern regression:**
   - Run `.\build\Release\ipad_host.exe --test-pattern --width 480 --height 270 --fps 30` and confirm USB detection, handshake, and raw BGRA streaming still work.
2. **Primary monitor smoke test (without virtual monitor topology changes):**
   - Run `.\build\Release\ipad_host.exe --monitor primary --bitrate 20` and confirm `DesktopCapturer`, `VideoProcessor`, and `H264EncoderMf` initialize cleanly (verify log shows hardware MFT name, or software fallback if unavailable).
3. **Virtual monitor lifecycle:**
   - With `virtual monitor: none`, connect the iPad and verify `vdctl status` shows the auto-created monitor at the expected aligned resolution and refresh rate.
   - Extend the desktop onto **iPad Monitor** in **Settings > System > Display**, drag a window across it, and verify smooth H.264 video + accurate BT.709 colors + responsive local cursor rendering on the iPad.
   - Press `q` (and also test `Ctrl+C` and cable unplug) and verify `vdctl status` returns `virtual monitor: none`.
   - Pre-create a monitor with `vdctl add 1920 1080 60`, run `ipad_host`, disconnect, and verify the pre-existing monitor is **not** removed.
4. **Recovery & edge cases:**
   - Trigger a UAC prompt / lock screen (`Win+L`) to force `DXGI_ERROR_ACCESS_LOST`, dismiss it, and confirm capture/encoding resumes automatically with a fresh IDR.
   - Leave the virtual monitor completely static for 10+ seconds and verify CPU/USB usage drops to the low-rate heartbeat while cursor movement stays fluid.
   - Test `--bitrate 8` and `--bitrate 40` overrides and confirm observed console throughput responds.
