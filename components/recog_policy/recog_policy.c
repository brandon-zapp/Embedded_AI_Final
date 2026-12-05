#include "recog_policy.h"

#include <stddef.h>

static bool elapsed(uint32_t now, uint32_t since, uint32_t ms)
{
    return (uint32_t)(now - since) >= ms;
}

void recog_policy_default_config(recog_policy_cfg_t *cfg, float threshold)
{
    cfg->threshold = threshold;
    cfg->matches_to_grant = 2;
    cfg->frames_to_decide = 3;
    cfg->rearm_absent_ms = 1000;
    cfg->rearm_max_ms = 4000;
}

static void reset_attempt(recog_policy_t *p)
{
    p->n = 0;
}

bool recog_policy_init(recog_policy_t *p, const recog_policy_cfg_t *cfg)
{
    if (p == NULL || cfg == NULL) return false;
    if (!(cfg->threshold >= -1.0f && cfg->threshold <= 1.0f)) return false;
    if (cfg->matches_to_grant == 0 || cfg->frames_to_decide < cfg->matches_to_grant ||
        cfg->frames_to_decide > RECOG_MAX_WINDOW)
        return false;
    p->cfg = *cfg;
    p->cooling_down = false;
    p->decided_ms = 0;
    p->seen_face = false;
    p->last_face_ms = 0;
    reset_attempt(p);
    return true;
}

static void decide(recog_policy_t *p, uint32_t now_ms)
{
    p->cooling_down = true;
    p->decided_ms = now_ms;
    reset_attempt(p);
}

recog_decision_t recog_policy_on_face(recog_policy_t *p, int id, float score, uint32_t now_ms,
                                      int *out_id, float *out_score)
{
    if (p == NULL) return RECOG_NONE;

    // A long gap since the last face ends a stale attempt or a cooldown
    if (p->seen_face && elapsed(now_ms, p->last_face_ms, p->cfg.rearm_absent_ms)) {
        p->cooling_down = false;
        reset_attempt(p);
    }
    p->seen_face = true;
    p->last_face_ms = now_ms;

    if (p->cooling_down) {
        if (!elapsed(now_ms, p->decided_ms, p->cfg.rearm_max_ms)) return RECOG_NONE;
        p->cooling_down = false;
        reset_attempt(p);
    }

    if (!(score == score)) score = -1.0f;  // NaN never matches
    p->ids[p->n] = id;
    p->scores[p->n] = score;
    p->n++;

    // Enough frames matching this frame's user?
    if (id >= 0 && score >= p->cfg.threshold) {
        int hits = 0;
        float sum = 0;
        for (int i = 0; i < p->n; i++) {
            if (p->ids[i] == id && p->scores[i] >= p->cfg.threshold) {
                hits++;
                sum += p->scores[i];
            }
        }
        if (hits >= p->cfg.matches_to_grant) {
            if (out_id) *out_id = id;
            if (out_score) *out_score = sum / hits;
            decide(p, now_ms);
            return RECOG_GRANT;
        }
    }

    if (p->n >= p->cfg.frames_to_decide) {
        int best = 0;
        for (int i = 1; i < p->n; i++) {
            if (p->scores[i] > p->scores[best]) best = i;
        }
        if (out_id) *out_id = p->ids[best];
        if (out_score) *out_score = p->scores[best];
        decide(p, now_ms);
        return RECOG_DENY;
    }
    return RECOG_NONE;
}

void recog_policy_on_no_face(recog_policy_t *p, uint32_t now_ms)
{
    if (p == NULL || !p->seen_face) return;
    if (elapsed(now_ms, p->last_face_ms, p->cfg.rearm_absent_ms)) {
        p->cooling_down = false;
        reset_attempt(p);
    }
}

int recog_policy_progress(const recog_policy_t *p)
{
    return (p == NULL || p->cooling_down) ? 0 : p->n;
}
