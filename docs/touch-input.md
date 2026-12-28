# Touch input

By default, touching the picture on the iPad controls Windows as a touchscreen would. A tap clicks, a drag scrolls or moves, a long press opens the context menu, and up to ten fingers work at once.

## Trackpad mode

With **Trackpad mode** on in the iPad app's settings, the whole iPad screen moves the Windows pointer like a laptop trackpad:

| Gesture | Action |
| --- | --- |
| Move one finger | Move the pointer |
| Tap | Click |
| Tap with two fingers | Right-click |
| Move two fingers | Scroll; the content follows the fingers |
| Tap, then touch again and move | Drag until the finger lifts |

The pointer can move across all displays, and Windows applies the pointer speed from its mouse settings.

## Turning touch on and off

Touch follows the Touch setting in effect for the connection. Change it with **Touch input** in the iPad app's settings or **t** in the host's console. Switching it off releases any finger that is held down.

## Which display receives touches

In the default touchscreen mode, the host sends touches to the active **iPad Monitor** virtual display. It looks the display up at the start of each gesture, so moving it in Windows Settings needs no restart. If that display is not active, touches are ignored and the console says so.

The host still streams a test pattern, so the iPad does not show the display you are touching. To try touch before desktop capture is finished, send it to the main display instead:

```powershell
.\build\Release\ipad_host.exe --touch-display primary
```

The top-left of the color bars is then the top-left of the main display.

## How it works

| File | Purpose |
| --- | --- |
| [src/protocol.h](../src/protocol.h) | `kTouchContacts` and `kPointerInput` messages and their validation |
| [src/touch_state.h](../src/touch_state.h) | Tracks fingers and maps `0..65535` picture positions to display pixels |
| [src/touch_injector.cpp](../src/touch_injector.cpp) | Finds the display and calls `InjectTouchInput` or, for Trackpad mode, `SendInput` on its own thread |

The touch message is a `u8` count, three reserved bytes, then eight bytes per finger: `u8 id` (0 to 9), `u8 phase` (0 down, 1 move, 2 up, 3 cancel), `u16` reserved, `u16 x`, `u16 y`. Each message lists every finger that is down plus those that just ended. A finger missing from a message is cancelled.

In Trackpad mode the iPad recognizes the gestures and sends `i16 dx`, `i16 dy`, `i16 wheelX`, `i16 wheelY` (120 per wheel notch), a `u8` mask of held buttons (1 primary, 2 secondary) and three reserved bytes.

Windows cancels a finger that is held still without updates, so the host repeats the last position every 50 ms.

## Limits

- Windows blocks injected input in windows that run as administrator, on UAC prompts and on the lock screen, unless the host has the same rights.
- Apple Pencil works as a finger in both modes. Pressure and tilt are not sent.

## Tests

The `touch.decoding`, `touch.mapping` and `touch.contacts` CTest groups check the message, the positions and the finger tracking. `touch.injection` injects real touches and pointer input into its own window on the main display. It needs a signed-in desktop, so do not touch the PC while it runs.

These still need a real PC and iPad:

1. Run the host with `--touch-display primary`. Tap, drag, long press and pinch, and check that each lands where you touched.
2. Add a virtual display with `vdctl add`, extend the desktop onto it and run the host without the option. Repeat with that display to the left of the main one, and with different display scaling on each.
3. Hold a finger down and press **t**. The finger should be released.
4. Turn on Trackpad mode and try every gesture in the table above. Check that pointer and scroll speed feel right.
5. Unplug the cable during a drag. The drag should end.
