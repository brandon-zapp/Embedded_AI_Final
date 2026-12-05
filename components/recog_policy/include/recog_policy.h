// Turns a stream of per-frame face matches into one decision per attempt.
// Pure C, no ESP-IDF calls, so it is unit tested on a PC (host_test/).
//
// One frame can be misleading (blur, a head turn), so:
//   - GRANT once `matches_to_grant` frames in the current attempt matched the
//     same enrolled user at or above the threshold.
//   - DENY once `frames_to_decide` frames were seen without that happening.
//   - After a decision, nothing more is decided until the face has been gone
//     for `rearm_absent_ms`, or `rearm_max_ms` has passed. One person standing
//     at the door counts as one attempt, not one failure per frame, so the
//     lockout in access_ctrl counts real attempts.
//   - If the face leaves mid-attempt for `rearm_absent_ms`, the attempt is
//     dropped without a decision.
// All times are milliseconds from a free-running clock (wraparound safe).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RECOG_MAX_WINDOW 8

typedef enum {
    RECOG_NONE = 0,
    RECOG_GRANT,
    RECOG_DENY,
} recog_decision_t;

typedef struct {
    float threshold;           // same value as access_config_t.match_threshold
    uint8_t matches_to_grant;  // e.g. 2
    uint8_t frames_to_decide;  // e.g. 3, >= matches_to_grant, <= RECOG_MAX_WINDOW
    uint32_t rearm_absent_ms;  // e.g. 1000
    uint32_t rearm_max_ms;     // e.g. 4000
} recog_policy_cfg_t;

typedef struct {
    recog_policy_cfg_t cfg;
    bool cooling_down;
    uint32_t decided_ms;
    bool seen_face;
    uint32_t last_face_ms;
    uint8_t n;  // frames in the current attempt
    int ids[RECOG_MAX_WINDOW];
    float scores[RECOG_MAX_WINDOW];
} recog_policy_t;

void recog_policy_default_config(recog_policy_cfg_t *cfg, float threshold);

// Returns false if the config is invalid.
bool recog_policy_init(recog_policy_t *p, const recog_policy_cfg_t *cfg);

// A usable face was seen. id/score: best enrolled match (id < 0 if none).
// On GRANT, *out_id/*out_score are the user and their mean score.
// On DENY, they are the best match seen during the attempt.
recog_decision_t recog_policy_on_face(recog_policy_t *p, int id, float score, uint32_t now_ms,
                                      int *out_id, float *out_score);

// No usable face this frame (none found, or too small / cut off).
void recog_policy_on_no_face(recog_policy_t *p, uint32_t now_ms);

// Frames counted so far in the current attempt (0 while cooling down).
int recog_policy_progress(const recog_policy_t *p);

#ifdef __cplusplus
}
#endif
