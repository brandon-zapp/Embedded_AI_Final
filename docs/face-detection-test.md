# Face detection test (on-board AI)

Runs Espressif's ESP-DL face models on the FireBeetle 2 ESP32-S3:

| Stage | Model | Output |
|---|---|---|
| Detection | `human_face_detect` MSR+MNP (int8) | box, score, 5 landmarks per face |
| Embedding | `human_face_recognition` MobileFaceNet `MFN_S8_V1` (int8) | 512 numbers per face, unit length |

Code: `components/face_ai/` (C wrapper around the C++ models) and the
`face_task` in `main/camera_test.c`. Nobody is enrolled yet, so this step only
shows the AI working; recognition comes next.

## Setup (once)

- `partitions.csv` gives the app 7 MB, because the models are built into the
  firmware (about 3.7 MB total).
- `sdkconfig.defaults` turns on the speed settings Espressif used for its
  benchmarks (compiler `-O2`, 240 MHz, 64 KB data cache, code in PSRAM).
- In the SDK Configuration Editor, **Door lock → What the firmware runs** =
  **Face detection test** (the default).

The first build downloads ESP-DL and the two models (a few MB) and takes
several minutes.

## Flash and look

`idf.py build flash monitor` (or the flame button in VS Code). Expected:

```
I face_ai: face models loaded in 1200 ms (detect: MSR+MNP, embed: MobileFaceNet, 512-d)
I camera_test: no face (detect 60 ms)
I camera_test: 1 face(s): box (118,52)-(204,160) 86x108, score 0.94 | detect 70 ms, embed 260 ms, vs last frame 0.88
```

With Wi-Fi set, the preview page draws a green box around the main face (yellow
for others) and shows the timings.

## What to check / record for the report

| Check | Expected |
|---|---|
| Face found when you look at the camera | score above ~0.8 |
| No face when you look away or cover the lens | `no face` |
| Detection time per frame | tens of ms |
| Embedding time per face | roughly 250 ms (Espressif lists 252 ms for this model on the S3) |
| "vs last frame" while you hold still | high, typically 0.8 or more |
| "vs last frame" right after someone else steps in | drops a lot |

The "vs last frame" number is the cosine similarity between this frame's face
and the previous one: the same measure the lock will use to compare you with
your enrolled face.

## Troubleshooting

- **Boxes are offset or the score is low in good light:** tell Claude; the
  camera's byte order or orientation may need flipping.
- **`face AI could not start`:** usually memory; send the boot log.
- **Build error about partitions or app too large:** check that
  `CONFIG_PARTITION_TABLE_CUSTOM=y` and `partitions.csv` is in the repo root.
