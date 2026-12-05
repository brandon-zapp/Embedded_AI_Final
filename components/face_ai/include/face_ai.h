// On-board face AI using Espressif's ESP-DL models:
//   - face detection: human_face_detect (MSR+MNP, int8), finds boxes + 5 landmarks
//   - face embedding: human_face_recognition (MobileFaceNet MFN, int8), turns a
//     face into FACE_AI_EMB_LEN numbers. Two photos of the same person give
//     vectors pointing the same way (high cosine similarity).
//
// C interface so the rest of the firmware stays in C.
#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FACE_AI_MAX_FACES 4
#define FACE_AI_EMB_LEN   512  // must match FACE_EMB_DIM in face_db.h

typedef struct {
    int x0, y0, x1, y1;  // box corners, frame pixels
    float score;         // detection confidence 0..1
    int kp[10];          // 5 landmarks as x,y pairs (eyes, nose, mouth corners)
    int has_kp;          // 1 if kp is filled in
} face_ai_face_t;

// Loads both models from flash. Takes a second or two; call once at startup.
esp_err_t face_ai_init(void);

// Finds faces in an RGB565 frame in esp32-camera byte order (high byte first).
// Writes up to max_faces results, largest face first, and returns how many.
int face_ai_detect(const uint8_t *rgb565, int width, int height,
                   face_ai_face_t *faces, int max_faces);

// Computes one face's embedding (FACE_AI_EMB_LEN floats, unit length) from the
// same frame it was detected in. The face must have landmarks (has_kp).
esp_err_t face_ai_embed(const uint8_t *rgb565, int width, int height,
                        const face_ai_face_t *face, float *emb);

// Cosine similarity of two unit-length embeddings, -1..1.
float face_ai_similarity(const float *a, const float *b);

#ifdef __cplusplus
}
#endif
