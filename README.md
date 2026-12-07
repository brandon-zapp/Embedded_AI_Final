# AI Face Recognition Door Lock (ESP32-S3)

A door lock that opens for enrolled faces. Face detection and face recognition
both run **on the microcontroller**: no cloud, no PC, no internet needed. A
2.0" LCD shows the live camera view and the lock status, a servo moves the
latch, and an optional web page lets you watch, enroll and delete faces from a
browser.

Embedded AI final project, built with ESP-IDF and Espressif's ESP-DL models.

## How it works

```
Camera ──► Detect face ──► Quality check ──► Embed face ──► Match ──► Decide ──► Servo + LCD
320x240     ESP-DL, ~40 ms   whole, close,     ESP-DL,        cosine     2 of 3      locked /
RGB565                       clear             512 numbers,   similarity  frames      unlocked
                                               ~262 ms        vs enrolled
```

1. **Detect.** `human_face_detect` (MSR+MNP, int8) finds faces and 5 landmarks.
2. **Quality check.** Only a whole face (box not touching the frame edge), at
   least 70 px wide, with detection score ≥ 0.80 is judged. Otherwise the screen
   says *Move back*, *Move closer* or *Face the camera*.
3. **Embed.** `human_face_recognition` (MobileFaceNet `MFN_S8_V1`, int8) turns
   the aligned face into 512 numbers. Photos of the same person point the same
   way.
4. **Match.** Cosine similarity against every enrolled face (1.0 = identical).
5. **Decide** (`components/recog_policy`). Unlock once **2 frames** in an
   attempt match the same person at or above the threshold (default **0.55**);
   deny after **3 frames** without that. One person at the door is one attempt.
6. **Access policy** (`components/access_ctrl`). Unlock for 5 s; **3 denials in
   60 s lock everyone out for 30 s**; a camera fault keeps the door locked. The
   servo goes to the locked angle at power-up, before anything else runs.

**Enrollment:** press the board's button (or use the web page) and look at the
camera. It takes 5 good shots, averages their embeddings and saves them to
flash, so enrollments survive power-off.

### Measured on the board

| | |
|---|---|
| Face detection | 34–41 ms per frame |
| Face embedding | ~262 ms per face (Espressif lists 252 ms for this model on the S3) |
| Full check | ~0.3 s, about 3 per second |
| Firmware size | ~3.7 MB including both models |
| Host unit tests | 146 checks, all passing |

## Hardware

| Part | Used for | Notes |
|---|---|---|
| **DFRobot FireBeetle 2 ESP32-S3** (DFR0975, N16R8) | Everything: camera, AI, LCD, Wi-Fi, servo PWM | 16 MB flash, 8 MB octal PSRAM, AI vector instructions |
| **GC2145 camera** (included with the board) | 2 MP camera, read at 320×240 RGB565 | Plugs into the board's camera connector |
| **DFRobot 2.0" 320×240 IPS LCD** (DFR0664, ST7789V) | Live camera view, face box, status | Connects with the included GDI ribbon cable. Its microSD slot isn't used |
| **Spektrum A334R 9 g sub-micro servo** (any 5 V hobby servo works) | Moves the latch | 4.8–6.0 V |
| Breadboard, jumper wires | Servo wiring | |
| Capacitor, 100–470 µF (recommended) | Across the servo's 5 V and GND | Stops the board resetting when the servo starts |
| USB-C data cable | Power, flashing and serial log | |

### Wiring

The camera and the LCD use their own connectors: no wires.

- **Camera:** ribbon into the camera connector, contacts facing the pins, latch closed.
- **LCD:** GDI ribbon from the board's GDI connector to the screen. The screen
  is used in landscape (320 wide × 240 tall).
- **Servo** (USB unplugged while wiring):

| Servo wire | FireBeetle 2 pin |
|---|---|
| Brown (ground) | **GND** |
| Red (power) | **VCC** (5 V from USB) |
| Yellow (signal) | **D12** (GPIO 12) |

D12 and D11 (GPIO 13) are the free header pins with the camera and LCD in use:
they're wired to the GDI connector's touch lines, which this screen doesn't
have.

<details>
<summary>Full pin map</summary>

| Function | GPIO |
|---|---|
| Camera I2C (SCCB) SDA / SCL | 1 / 2 (also the AXP313A camera power chip on v1.0 boards) |
| Camera XCLK, PCLK, VSYNC, HREF | 45, 5, 6, 42 |
| Camera data Y2–Y9 | 39, 40, 41, 4, 7, 8, 46, 48 |
| LCD SPI SCLK / MOSI | 17 / 15 |
| LCD CS / DC / RST | 18 / 3 / 38 |
| LCD backlight | 21 (also the onboard LED) |
| User button (enroll) | 47 |
| Servo signal | 12 |

</details>

## Recreate it

### 1. Install ESP-IDF

Install **ESP-IDF v5.5** (tested on 5.5.6) for the ESP32-S3. On Windows the
easiest way is VS Code with the **Espressif IDF** extension: run its setup and
pick v5.5.x.

### 2. Get the code

```powershell
git clone https://github.com/brandon-zapp/Embedded_AI_Final.git
cd Embedded_AI_Final
```

Open the folder in VS Code. The project targets `esp32s3`; `sdkconfig.defaults`
sets the flash, PSRAM, partition table and the speed settings the AI models
need.

### 3. Settings (optional, for the web page)

Open the **SDK Configuration Editor** (or `idf.py menuconfig`) → **Door lock**:

| Setting | Default | What it does |
|---|---|---|
| What the firmware runs | Door lock | Also: face detection test, camera test, simulated scenario |
| Wi-Fi network name / password | empty | Needed only for the web page. 2.4 GHz WPA2 with a plain password (a phone hotspot works; campus login networks don't) |
| Name used when enrolling with the button | Brandon | Later button enrollments become Guest 1, Guest 2, ... |
| Match threshold (percent) | 55 | Similarity needed to unlock |
| Seconds the lock stays open | 5 | |
| LCD: rotate 180 / mirror camera / invert colors / swap red-blue | off / on / on / off | Fixes for screen orientation and color |
| Servo signal pin / locked angle / unlocked angle | 12 / 20° / 110° | Swap the angles if it turns the wrong way for your latch |

Settings are saved in your local `sdkconfig`, which Git ignores (it holds your
Wi-Fi password).

### 4. Build, flash, monitor

```powershell
idf.py build flash monitor
```

or the **Build, Flash and Monitor** (flame) button in VS Code. The first build
downloads `esp32-camera`, ESP-DL and the two face models (a few MB) and takes a
few minutes; `dependencies.lock` pins the exact versions. If flashing can't
connect, hold **BOOT**, tap **RST**, release BOOT and flash again.

### 5. Use it

1. On boot the servo moves to locked and the screen shows **LOCKED**.
2. Press the button on **GPIO 47** and look at the camera from about arm's
   length. After 5 shots the screen shows **Enrolled Brandon**.
3. Step away and come back: **WELCOME Brandon**, the servo opens for 5 s, then
   locks again.
4. Someone not enrolled gets **ACCESS DENIED**; three tries in a minute shows
   **LOCKED OUT** for 30 s.

**Web page** (if Wi-Fi is set): open the `http://...` address printed in the
serial log, from a device on the same network. It shows the live camera with
the face box, the lock status, an **Enroll** box for any name and a **Delete**
button per person. **Hold the GPIO 47 button for 5 s** to delete everyone.

The serial log prints a `LOG,...` line for every access event and a
`SCORE,uptime_ms,best_match,score,face_score` line for every checked face,
which is the data for choosing the threshold (`docs/door-lock.md`).

## Repository layout

```
main/                  Application
  doorlock_app.c       Recognition task, enrollment, decisions, web endpoints
  doorlock_page.html   Web page (embedded in the firmware)
  lcd_ui.c             ST7789 driver setup and display task
  lcd_screen.c         Screen layout (pure C, previewable on a PC)
  lock_servo.c         Servo PWM (LEDC, 50 Hz)
  face_store.c         Saves enrolled faces to the "facedb" flash partition
  net_preview.c        Wi-Fi + web server
  camera_test.c        Camera and face detection bring-up modes
  main.c               Picks the mode from menuconfig
components/
  camera_hw/           Camera power (AXP313A) + GC2145 setup
  face_ai/             C wrapper around ESP-DL face detect + recognition
  face_db/             Enrolled faces: enroll, match, save/load (pure C)
  recog_policy/        Turns per-frame matches into one decision (pure C)
  access_ctrl/         Lock state machine: unlock timer, lockout, faults (pure C)
  access_log/          CSV access log lines (pure C)
host_test/             Unit tests for the pure C components, run on a PC
docs/                  Bring-up guides: camera, face detection, door lock
tools/gen_lcd_font.py  Generates the LCD's bitmap fonts
prototype/             Early Python model of the access flow (no hardware)
partitions.csv         7 MB app (firmware + models), 128 KB for enrolled faces
```

## Tests

The hardware-free logic (`access_ctrl`, `face_db`, `access_log`,
`recog_policy`) is unit tested on a PC with any C compiler and CMake:

```powershell
cmake -S host_test -B host_test/build
cmake --build host_test/build
host_test/build/host_tests
```

Expected last line: `146 checks, 0 failed`. See `host_test/README.md`.

## Limitations

- **Photos can fool it.** The camera sees a flat image, so a printed photo or a
  phone screen showing an enrolled face can unlock it. A PIN or second check
  would fix this.
- **Lighting matters.** Scores drop in dim or back-lit scenes; test where you
  will demo.
- **Threshold.** 0.55 is a starting point (Espressif's example uses 0.50); set it
  from your own `SCORE` data.
- The web page has no login: use it only on a private network.

## Built with

- [ESP-IDF](https://github.com/espressif/esp-idf) v5.5
- [esp32-camera](https://github.com/espressif/esp32-camera) (GC2145 driver)
- [ESP-DL](https://github.com/espressif/esp-dl) `human_face_detect` and `human_face_recognition` models
- ESP-IDF `esp_lcd` ST7789 driver; DejaVu Sans Bold for the LCD font
