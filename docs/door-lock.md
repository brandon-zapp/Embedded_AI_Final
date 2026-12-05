# Door lock: enrollment and recognition

The default firmware mode (**Door lock → What the firmware runs → Door lock**).
Code: `main/doorlock_app.c`, web page `main/doorlock_page.html`, saved faces
`main/face_store.c`, decision rules `components/recog_policy/`.

## How a face is handled

1. **Detect** the face (ESP-DL, ~40 ms).
2. **Quality check**: the face must be whole (box not touching the frame edge),
   at least 70 px wide, and detected with score ≥ 0.80. Otherwise the page
   says *Move back*, *Move closer* or *Face the camera*, and nothing is matched.
3. **Embed** it into 512 numbers (MobileFaceNet, ~260 ms).
4. **Match** against every enrolled face (cosine similarity, 1.0 = identical).
5. **Decide** (`recog_policy`): unlock once **2 frames** in the attempt match the
   same person at or above the **threshold**; deny after **3 frames** without
   that. One person standing at the door counts as one attempt, so the
   lockout counts real attempts.
6. **Access policy** (`access_ctrl`): unlock for 5 s; 3 denials within 60 s
   lock everyone out for 30 s; a camera fault keeps the door locked.

## Enroll

- **Button:** press the board's user button (GPIO 47). The first press enrolls
  the name from menuconfig (`Brandon` by default); later presses add
  "Guest 1", "Guest 2", ...
- **Web page:** type a name and press **Enroll**.

Then look straight at the camera from about arm's length until it shows
*Enrolled*. It takes 5 good samples (~2 s) and averages them. Enrolling the same
name again replaces the old face. Faces are saved in flash (`facedb`
partition) and survive power-off.

Delete one person with **Delete** on the web page, or **hold the button for
5 s** to delete everyone.

## Serial log lines

```
LOG,12.345,GRANTED,UNLOCKED,1,Brandon,0.712       access events (same format as the SD log idea)
SCORE,12345,Brandon,0.712,0.98                     every checked face: best match, score, detection score
```

## Picking the threshold (report figure)

1. Copy the `SCORE` lines from the monitor into a text file while:
   - you stand at the door normally for ~30 s (genuine scores), then
   - 2-3 other people do the same, plus a photo of a stranger (impostor scores).
2. Plot both groups' scores as histograms. The threshold goes in the gap:
   high enough that no impostor reaches it, low enough that you almost always do.
3. Set it in menuconfig: **Door lock → Match threshold** (percent; default 55).
   Espressif's own example uses 0.50 for this model.

Known limit: a printed photo or phone screen showing an enrolled face can pass,
because the model only sees a flat image.
