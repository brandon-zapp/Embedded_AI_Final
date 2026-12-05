// The door lock: camera -> face detection -> quality check -> face embedding
// -> match against enrolled faces -> recog_policy -> access_ctrl -> lock.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "access_ctrl.h"
#include "face_ai.h"
#include "face_db.h"

#define DOORLOCK_MSG_LEN 112

// Snapshot of what the lock is doing, for the web page (and later the LCD)
typedef struct {
    access_state_t state;
    const char *banner;  // "locked", "granted", "denied", "lockout", "enrolling", "error"
    char message[DOORLOCK_MSG_LEN];
    char name[FACE_NAME_LEN];  // user from the last decision ("" if none)
    float score;               // best match score of the last checked face, -2 if none
    bool lock_open;
    bool enrolling;
    int enroll_count, enroll_needed;
    int n_faces;
    face_ai_face_t faces[FACE_AI_MAX_FACES];
    bool face_ok;  // faces[0] passed the quality check
    uint32_t detect_ms, embed_ms;
    float threshold;
    int n_users;
    int user_ids[FACE_DB_MAX_USERS];
    char user_names[FACE_DB_MAX_USERS][FACE_NAME_LEN];
} doorlock_status_t;

// Starts the camera, models, button, web page and the recognition task.
void doorlock_app_run(void);

void doorlock_get_status(doorlock_status_t *out);

// Thread-safe requests, carried out by the recognition task.
// name NULL or "" -> the owner name from menuconfig, or "Guest N" if taken.
bool doorlock_request_enroll(const char *name);
bool doorlock_request_delete(int id);
bool doorlock_request_clear(void);
