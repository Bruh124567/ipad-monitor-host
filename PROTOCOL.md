# iPad Monitor wire protocol (version 1)

This is the one description of the messages exchanged by the Windows host
([ipad-monitor-host](https://github.com/Bruh124567/ipad-monitor-host), `src/protocol.h`) and the iPad app
([iPad-Monitor-Client](https://github.com/Bruh124567/iPad-Monitor-Client), `Sources/Protocol.swift`).
Change this file first, then both implementations.

- The iPad app listens on TCP port `7878`. The PC connects to it through the USB cable (`usbmuxd`).
- One PC connection at a time. All integers are little-endian and there is no padding beyond the fields listed.
- A receiver ignores channels, message types and feature bits it does not know. That is how version 1 grows
  without a version bump.
- A receiver accepts a control payload that is longer than it expects and ignores the extra bytes.

## Message header

Every message in both directions starts with this 20-byte header.

| Offset | Type | Field | Meaning |
| :--- | :--- | :--- | :--- |
| 0 | `u32` | magic | `0x4E4D5049` (bytes `49 50 4D 4E`, `"IPMN"`) |
| 4 | `u8` | version | `1` |
| 5 | `u8` | channel | See below |
| 6 | `u16` | type | Message type within the channel |
| 8 | `u32` | length | Payload bytes after the header, at most 64 MiB |
| 12 | `u64` | ptsUs | Video: microseconds since the stream started. Otherwise `0` |

| Channel | Name | Direction |
| :--- | :--- | :--- |
| 0 | Control | Both |
| 1 | Video | PC to iPad |
| 2 | Audio | Reserved, no messages defined yet |
| 3 | Touch | iPad to PC |
| 4 | Telemetry | iPad to PC |
| 5 | Cursor | PC to iPad |

## Feature bits

`u16 flags` in `Hello`, `HelloAck` and `SettingsUpdate`.

| Bit | Name | Kind | Meaning |
| :--- | :--- | :--- | :--- |
| `1 << 0` | Touch | Setting | iPad touches control the PC |
| `1 << 1` | Audio | Setting | PC audio plays on the iPad |
| `1 << 2` | Overlay | Setting | FPS and battery overlay on the iPad |
| `1 << 3` | H264 | Capability | The iPad can decode `Video / FrameH264` |
| `1 << 4` | Cursor | Capability | The iPad draws the pointer itself from the Cursor channel |

**Settings** can change at any time through `SettingsUpdate`. **Capabilities** are fixed by `Hello` for the whole
connection. Both sides ignore the capability bits in `SettingsUpdate`, so an update that leaves them out does not
turn video off.

The effective flags are the features that are on for this connection. They start as the iPad's flags in `Hello` AND
the PC's switches. After that the latest change to a setting wins, whichever side made it.

## Control (channel 0)

| Type | Name | Direction | Payload |
| :--- | :--- | :--- | :--- |
| 1 | Hello | iPad to PC | Session parameters |
| 2 | HelloAck | PC to iPad | Session parameters |
| 3 | SettingsUpdate | Both | `u16 flags`, optionally followed by `u16 0`. Accept 2 bytes or more |
| 4 | Ping | PC to iPad | `u64` sender timestamp |
| 5 | Pong | iPad to PC | The Ping payload, unchanged |
| 6 | Bye | Both | Empty. The sender is closing the connection |
| 7 | RequestKeyframe | iPad to PC | Empty. See [Keyframes](#keyframes) |

Session parameters: `u32 version`, `u32 width`, `u32 height`, `u16 fps`, `u16 flags`.

- The iPad speaks first. `Hello` holds the screen size in pixels (landscape), the highest refresh rate and the
  iPad's flags.
- `HelloAck` holds the expected stream size, the highest stream rate and the effective flags. The stream size is
  a hint: the size in each video message is the one that counts, and it can change during a connection.
- `SettingsUpdate` from the iPad carries every feature it wants on for this connection: the current effective flags
  with the moved switch changed, not its saved settings. The host changes only the setting bits that differ from the
  effective flags, and always answers with a `SettingsUpdate`.
- `SettingsUpdate` from the PC carries the new effective flags.

## Video (channel 1)

The PC sends `FrameH264` when the effective flags include H264. Otherwise it sends the raw test picture, so an
older app still shows something.

### Type 1: FrameRawBgra

`u32 width`, `u32 height`, `u32 stride` (always `width * 4`), then `stride * height` bytes of BGRA pixels.

### Type 2: FrameH264

| Offset | Type | Field | Meaning |
| :--- | :--- | :--- | :--- |
| 0 | `u32` | width | Visible picture width in pixels, even |
| 4 | `u32` | height | Visible picture height in pixels, even |
| 8 | `u32` | flags | Bit 0 = keyframe. Other bits are `0` and must be ignored |
| 12 | bytes | data | H.264 in Annex-B form, up to the end of the payload |

- One message holds exactly one complete picture (one access unit), which can be several slices.
- NAL units are separated by start codes. Accept both `00 00 01` and `00 00 00 01`.
- There are no B-frames. Pictures arrive in display order and `ptsUs` always increases. Show each one as soon as
  it is decoded; `ptsUs` is not a schedule.
- 8-bit 4:2:0, progressive, Main or High profile, at most 4096 pixels on either side and level 5.2.
- The colour is BT.709, video range (16 to 235). Assume this when the stream does not say so.
- The coded size can be larger than `width` x `height` because H.264 works in blocks of 16. The SPS holds the
  cropping, so a decoder normally returns the visible size already.
- SEI and access unit delimiter NAL units may appear anywhere H.264 allows them. A decoder may drop them.

### Keyframes

- A message with the keyframe flag holds SPS, PPS and an IDR picture. Decoding can start at any keyframe.
- The first H.264 message of a connection is a keyframe. So is the first one after any interruption on the PC
  (lock screen, resolution change, display change), and the picture size may be different from there on.
- When the SPS or PPS in a keyframe differ from the previous ones, rebuild the decoder.
- The iPad sends `RequestKeyframe` when it cannot decode, or when it returns to the foreground. It then drops
  pictures until a keyframe arrives, and repeats the request at most twice a second. The PC answers with a
  keyframe, usually as the next picture.

### Type 3: VideoPaused

`u32 reason`:

| Reason | Meaning |
| :--- | :--- |
| 1 | Windows doesn't let the host see the desktop, usually because of the lock screen or a UAC prompt |
| 2 | The chosen display is not active, for example because Windows has not been extended onto it |
| 3 | The PC can't capture or encode the display at the moment and keeps trying |

Treat an unknown reason like 3.

- The PC sends it once when it has had no picture to send for about a second, and again if the reason changes. It can
  also arrive before the first picture of a connection.
- The pause ends with the next `FrameH264`, which is a keyframe. There is no separate message for that.
- The iPad keeps the last picture and hides the pointer while video is paused.

### Quiet periods

The PC sends a picture when the desktop changes. While nothing changes it repeats the last picture about twice a
second, so a still desktop is never reported as paused. `Ping` continues during a pause. Missing video does not
mean a lost connection.

## Touch (channel 3)

### Type 1: TouchContacts

`u8 count` (0 to 10), `u8[3]` reserved (`0`), then `count` entries of 8 bytes:

| Offset | Type | Field | Meaning |
| :--- | :--- | :--- | :--- |
| 0 | `u8` | id | Finger, 0 to 9 |
| 1 | `u8` | phase | 0 down, 1 move, 2 up, 3 cancel |
| 2 | `u16` | reserved | `0` |
| 4 | `u16` | x | 0 (left) to 65535 (right) across the picture |
| 6 | `u16` | y | 0 (top) to 65535 (bottom) across the picture |

- Positions are relative to the streamed picture without the letterbox bars, so they do not depend on the stream
  or monitor resolution.
- Each message lists every finger that is down plus those that just ended. A finger missing from a message is
  cancelled, so `count` 0 releases everything.
- Sent only while the effective flags include Touch.

### Type 2: PointerInput

Used instead of `TouchContacts` when the iPad is set to work as a trackpad. That is a setting on the iPad only, so it
has no feature bit. The payload is exactly 12 bytes:

| Offset | Type | Field | Meaning |
| :--- | :--- | :--- | :--- |
| 0 | `i16` | dx | Pointer movement to the right. Windows applies the user's pointer speed |
| 2 | `i16` | dy | Pointer movement down |
| 4 | `i16` | wheelX | Scrolling in Windows wheel units, 120 per notch. Positive is right |
| 6 | `i16` | wheelY | Scrolling in Windows wheel units, 120 per notch. Positive is up |
| 8 | `u8` | buttons | Every button currently held: bit 0 primary, bit 1 secondary |
| 9 | `u8[3]` | reserved | `0` |

- The PC moves the pointer first, then applies button changes, then scrolls.
- Sent only while the effective flags include Touch. Switching Touch off or disconnecting releases held buttons.

## Telemetry (channel 4)

Type 1, DeviceStatus: `u8 battery` (0 to 100, 255 = unknown), `u8 charging` (0 or 1), `u16 fps` (frames actually
drawn in the last second). The iPad sends it about once a second.

## Cursor (channel 5)

Sent only when the effective flags include Cursor. Without that bit the PC draws the pointer into the video, so
the iPad never has to handle both.

### Type 1: CursorPosition

| Offset | Type | Field | Meaning |
| :--- | :--- | :--- | :--- |
| 0 | `i32` | x | Left edge of the pointer image, in desktop pixels. Can be negative |
| 4 | `i32` | y | Top edge of the pointer image, in desktop pixels. Can be negative |
| 8 | `u32` | desktopWidth | Width of the captured desktop in pixels |
| 12 | `u32` | desktopHeight | Height of the captured desktop in pixels |
| 16 | `u32` | shapeId | The CursorShape to draw |
| 20 | `u8` | visible | `0` or `1` |
| 21 | `u8[3]` | reserved | `0` |

The desktop can be larger than the video picture, because the PC scales large monitors down. Multiply positions
and the size of the pointer image by `picture width on screen / desktopWidth`. `x` and `y` are already corrected
for the hotspot.

### Type 2: CursorShape

`u32 shapeId`, `u32 width`, `u32 height`, `i32 hotX`, `i32 hotY`, then `width * height * 4` bytes of BGRA pixels
with straight (not premultiplied) alpha.

The PC sends a shape before the first position that uses it, and again whenever the pointer changes. The iPad only
needs to keep the newest one.
