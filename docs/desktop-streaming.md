# Desktop streaming

`ipad_host` captures one Windows display, compresses it as H.264 and sends it to the iPad over USB.
[PROTOCOL.md](../PROTOCOL.md) describes the messages. The original design is in
[the plan](plan/desktop-capture-and-encoding.md); the differences are listed [below](#differences-from-the-plan).

## Options

| Option | Default | Meaning |
| :--- | :--- | :--- |
| `--monitor virtual` | Yes | Adds a virtual monitor when the iPad connects and removes it on disconnect. A monitor that already exists is used and left alone |
| `--monitor primary` | | Streams the main display. Adds no monitor |
| `--monitor N` | | Streams active display number N, counting from 0 |
| `--bitrate N` | 20 | Video bit rate in Mbps, 2 to 100 |
| `--width N`, `--height N` | iPad resolution | Largest picture size, 64 to 4096. Also the size of an added virtual monitor (at least 320x240) |
| `--fps N` | iPad refresh rate | Highest frame rate. A display never streams above 60 |
| `--test-pattern` | | Streams the uncompressed colour bars (480x270 at 30 fps unless set) |

An iPad app that can't decode H.264 gets the test pattern and the console says so.

`q`, Ctrl+C and closing the console window all remove the added monitor before the host ends. If the host is killed,
run `vdctl remove`.

If the console says that Windows isn't using the iPad Monitor display yet, press **Win+P** and choose **Extend**. The
host does not change the display arrangement itself.

## How it works

1. `virtual_monitor` adds the monitor through the driver and finds the display to capture.
2. `capture` copies each new picture with DXGI Desktop Duplication, on the GPU that owns the display. If the iPad does
   not draw the pointer itself, the pointer is drawn into the picture.
3. `video_processor` scales, rotates and converts the picture to NV12 on the GPU. Drivers without a video processor,
   which are mostly virtual machines, use slow CPU code instead (`nv12_convert.h`).
4. `h264_encoder_mf` encodes with the GPU's Media Foundation encoder and falls back to Microsoft's software encoder.
5. `desktop_stream` runs the loop: a picture per change, two per second when nothing changes, a keyframe on request,
   a fresh start after a lock screen, UAC prompt or display change, and a pause message when that takes over a second.

## Tests

`ctest --test-dir build -C Release -R '^video\.'` runs them all. None needs the driver or an iPad.

| CTest entry | Checks |
| --- | --- |
| `video.protocol` | Message layouts against the bytes in PROTOCOL.md |
| `video.size` | Picture and virtual monitor sizes, including the H.264 limits |
| `video.annexb` | Finding NAL units, and adding SPS and PPS to keyframes |
| `video.cursor` | Conversion, rotation and drawing of pointer images |
| `video.convert` | Colours and rotation of the CPU conversion |
| `video.encoder` | The software encoder: one picture out per picture in, keyframes on request |
| `video.capture` | Six seconds of the main display through the whole path. Skipped if the display can't be captured |

To check capture and the hardware encoder on a real PC without an iPad, make a recording and open it in a player such
as VLC. The first lines show the encoder in use:

```powershell
.\build\Release\video_tests.exe capture desktop.h264
```

## Differences from the plan

- The pointer position message also carries the desktop size, because the video can be smaller than the desktop.
- Added a `VideoPaused` message, so the iPad can tell a pause from a still desktop.
- Without the Cursor feature the host draws the pointer into the video.
- Rotated displays are turned upright instead of only logging a warning.
- The encoder picks the lowest H.264 level that fits, instead of always 5.2.
- The CPU conversion for drivers without a video processor is new.
