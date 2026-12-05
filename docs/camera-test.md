# Camera bring-up test

Checks the FireBeetle 2 ESP32-S3 camera on its own, before the display, servo
and face model are added. Code: `components/camera_hw/` (power + camera setup)
and `main/camera_test.c` (stats loop + browser preview).

## 1. Settings (menuconfig)

In VS Code open the **SDK Configuration Editor** (or run `idf.py menuconfig`)
and find the **Door lock** section:

- **What the firmware runs:** `Camera test` (the default). Switch to
  `Simulated door lock scenario` to get the old scripted demo back.
- **Wi-Fi network name / password:** needed only for the browser preview.
  The ESP32 can only join **2.4 GHz** WPA2 networks with a plain password.
  School Wi-Fi with a username login won't work; a phone hotspot set to
  2.4 GHz (on iPhone: turn on "Maximize Compatibility") does.

The Wi-Fi password is saved only in your local `sdkconfig`, which Git ignores.

## 2. Build, flash, monitor

The first build downloads the `esp32-camera` driver automatically.

```powershell
idf.py build flash monitor
```

## 3. What you should see

```
I camera_hw: no AXP313A found (board v1.1 or later): camera power is always on
I camera_hw: camera ready: sensor PID 0x2145, 320x240 RGB565
I camera_test: frame 320x240, 153600 bytes, 25.0 fps, brightness 118/255
I camera_test: *** Camera preview: open http://192.168.x.x/ in a browser ... ***
```

(On a v1.0 board the first line says `camera power on (AXP313A)` instead.)

Checks:

| Test | Pass |
|---|---|
| Camera detected | `camera ready` line, sensor PID `0x2145` |
| Frames arrive | a `frame 320x240 ...` line every 2 s, 153600 bytes each |
| Real image data | cover the lens: brightness drops near 0; point at a lamp: it rises |
| Picture looks right | browser page shows a live image, in focus, right way up |
| Frame rate | note the fps for the report (camera only, before face detection) |

## Troubleshooting

- **`camera init failed` / sensor not detected:** unplug USB, reseat the
  camera ribbon (contacts facing the right way, latch closed), plug back in.
  A full power cycle matters; the reset button alone may not be enough.
- **`no frame from camera` repeating:** usually the ribbon cable or a loose
  connection; power cycle.
- **Wi-Fi keeps retrying:** wrong password, a 5 GHz-only network, or a
  network that needs a login page.
- **Picture upside down or mirrored:** fine for now; it gets fixed in software
  with `set_vflip` / `set_hmirror` once you've seen which way it is.
- **Colors look odd:** expected for a few seconds while auto white balance
  settles.
