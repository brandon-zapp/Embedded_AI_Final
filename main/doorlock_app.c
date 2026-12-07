#include "doorlock_app.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "access_log.h"
#include "camera_hw.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "face_store.h"
#if CONFIG_DOORLOCK_LCD
#include "lcd_ui.h"
#endif
#if CONFIG_DOORLOCK_SERVO
#include "lock_servo.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net_preview.h"
#include "recog_policy.h"
#include "sdkconfig.h"

static const char *TAG = "doorlock";

#define FRAME_W 320  // CAMERA_HW_FRAME_SIZE
#define FRAME_H 240

// Face quality check: only clear, whole, big-enough faces are matched
#define MIN_DETECT_SCORE 0.80f
#define MIN_FACE_WIDTH   70  // pixels
#define EDGE_MARGIN      3   // box must not touch the frame edge (face cut off)

#define ENROLL_SAMPLES        5
#define ENROLL_TIMEOUT_MS     20000
#define ENROLL_MIN_SIMILARITY 0.30f  // each sample vs the first: rejects a second person
#define SHOW_RESULT_MS        2500   // how long "Not recognized" / "Enrolled" stays up
#define CAMERA_FAIL_LIMIT     10     // frames in a row before declaring a camera fault

#define BUTTON_GPIO   GPIO_NUM_47  // FireBeetle 2 S3 user button
#define CLEAR_HOLD_MS 5000         // hold this long to delete all faces

typedef enum { REQ_NONE, REQ_ENROLL, REQ_DELETE, REQ_CLEAR } req_kind_t;

static SemaphoreHandle_t s_cam_lock;
static SemaphoreHandle_t s_lock;  // guards s_status and the pending request
static doorlock_status_t s_status;
static req_kind_t s_req;
static char s_req_name[FACE_NAME_LEN];
static int s_req_id;

// Owned by the recognition task
static face_db_t *s_db;
static access_ctrl_t s_ctrl;
static recog_policy_t s_policy;
static bool s_lock_open;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

// ---------- requests (any task) ----------

static bool post_request(req_kind_t kind, const char *name, int id)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = s_req == REQ_NONE;
    if (ok) {
        s_req = kind;
        s_req_id = id;
        snprintf(s_req_name, sizeof(s_req_name), "%s", name ? name : "");
    }
    xSemaphoreGive(s_lock);
    return ok;
}

bool doorlock_request_enroll(const char *name) { return post_request(REQ_ENROLL, name, -1); }
bool doorlock_request_delete(int id) { return post_request(REQ_DELETE, NULL, id); }
bool doorlock_request_clear(void) { return post_request(REQ_CLEAR, NULL, -1); }

void doorlock_get_status(doorlock_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}

// ---------- lock output + event log ----------

static void set_lock(bool open)
{
    if (open == s_lock_open) return;
    s_lock_open = open;
#if CONFIG_DOORLOCK_SERVO
    lock_servo_set_open(open);
#endif
    ESP_LOGI(TAG, "LOCK %s", open ? "OPEN" : "closed");
}

static void log_event(access_event_t evt, int user_id, float score)
{
    if (evt != ACCESS_EVT_NONE) {
        char line[96];
        if (access_log_format(line, sizeof(line), now_ms(), evt, s_ctrl.state, user_id,
                              face_db_name(s_db, user_id), score) > 0) {
            printf("LOG,%s", line);
        }
    }
    set_lock(access_should_unlock(&s_ctrl));
}

// ---------- helpers ----------

static int find_user(const char *name)
{
    for (int i = 0; i < FACE_DB_MAX_USERS; i++) {
        if (s_db->rec[i].used && strcmp(s_db->rec[i].name, name) == 0) return s_db->rec[i].id;
    }
    return -1;
}

// Keeps letters, digits, space, '-' and '_' so names are safe in logs and JSON
static void clean_name(char *dst, size_t len, const char *src)
{
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 1 < len; i++) {
        char c = src[i];
        if (isalnum((unsigned char)c) || c == ' ' || c == '-' || c == '_') dst[j++] = c;
    }
    while (j > 0 && dst[j - 1] == ' ') j--;
    dst[j] = '\0';
}

static void pick_enroll_name(char *dst, size_t len, const char *requested)
{
    clean_name(dst, len, requested);
    if (dst[0]) return;
    clean_name(dst, len, CONFIG_DOORLOCK_OWNER_NAME);
    if (dst[0] && find_user(dst) < 0) return;
    for (int n = 1; n < 100; n++) {
        snprintf(dst, len, "Guest %d", n);
        if (find_user(dst) < 0) return;
    }
}

// NULL if the face is good enough to match, otherwise a hint for the user
static const char *quality_hint(const face_ai_face_t *f)
{
    if (f->x0 < EDGE_MARGIN || f->y0 < EDGE_MARGIN || f->x1 > FRAME_W - 1 - EDGE_MARGIN ||
        f->y1 > FRAME_H - 1 - EDGE_MARGIN)
        return "Move back and center your face";
    if (f->x1 - f->x0 < MIN_FACE_WIDTH) return "Move closer";
    if (f->score < MIN_DETECT_SCORE || !f->has_kp) return "Face the camera and hold still";
    return NULL;
}

// ---------- recognition task ----------

typedef struct {
    bool active;
    char name[FACE_NAME_LEN];
    int count;
    uint32_t started_ms;
    float *samples;  // ENROLL_SAMPLES x FACE_AI_EMB_LEN
} enroll_t;

static void finish_enroll(enroll_t *en, char *result, size_t len)
{
    en->active = false;
    int old = find_user(en->name);
    if (old >= 0) face_db_remove(s_db, old);  // re-enrolling replaces the old face
    int id = face_db_enroll(s_db, en->name, en->samples, en->count);
    if (id < 0) {
        snprintf(result, len, "Enrollment failed (%s)", id == FACE_DB_ERR_FULL ? "database full" : "error");
        ESP_LOGE(TAG, "%s", result);
        return;
    }
    face_store_save(s_db);
    recog_policy_init(&s_policy, &s_policy.cfg);  // start fresh
    snprintf(result, len, "Enrolled %s", en->name);
    ESP_LOGI(TAG, "enrolled \"%s\" as user %d from %d samples (%d user(s) total)", en->name, id,
             en->count, face_db_count(s_db));
}

static void recognition_task(void *arg)
{
    uint8_t *frame = heap_caps_malloc(FRAME_W * FRAME_H * 2, MALLOC_CAP_SPIRAM);
    float *emb = heap_caps_malloc(FACE_AI_EMB_LEN * sizeof(float), MALLOC_CAP_SPIRAM);
    enroll_t en = {.samples = heap_caps_malloc(ENROLL_SAMPLES * FACE_AI_EMB_LEN * sizeof(float),
                                               MALLOC_CAP_SPIRAM)};
    if (!frame || !emb || !en.samples || face_ai_init() != ESP_OK) {
        ESP_LOGE(TAG, "face AI could not start");
        vTaskDelete(NULL);
        return;
    }

    int cam_fails = 0;
    float last_score = -2;
    char last_name[FACE_NAME_LEN] = "";
    char result[DOORLOCK_MSG_LEN] = "";  // short-lived message (denied, enrolled, ...)
    const char *result_banner = NULL;
    uint32_t result_until = 0;

    printf("LOG,%s", ACCESS_LOG_HEADER);
    printf("SCORE,uptime_ms,best_match,score,face_score\n");

    while (1) {
        uint32_t now = now_ms();

        // --- requests from the button / web page ---
        req_kind_t req;
        char req_name[FACE_NAME_LEN];
        int req_id;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        req = s_req;
        memcpy(req_name, s_req_name, sizeof(req_name));
        req_id = s_req_id;
        s_req = REQ_NONE;
        xSemaphoreGive(s_lock);

        if (req == REQ_ENROLL) {
            pick_enroll_name(en.name, sizeof(en.name), req_name);
            en.active = true;
            en.count = 0;
            en.started_ms = now;
            ESP_LOGI(TAG, "enrolling \"%s\": look at the camera", en.name);
        } else if (req == REQ_DELETE) {
            const char *nm = face_db_name(s_db, req_id);
            if (nm) {
                snprintf(result, sizeof(result), "Deleted %s", nm);
                face_db_remove(s_db, req_id);
                face_store_save(s_db);
                ESP_LOGI(TAG, "%s", result);
                result_banner = "locked";
                result_until = now + SHOW_RESULT_MS;
            }
        } else if (req == REQ_CLEAR) {
            face_db_init(s_db);
            face_store_save(s_db);
            en.active = false;
            snprintf(result, sizeof(result), "All faces deleted");
            ESP_LOGW(TAG, "%s", result);
            result_banner = "locked";
            result_until = now + SHOW_RESULT_MS;
        }

        log_event(access_tick(&s_ctrl, now), -1, 0);

        // --- newest frame (copied, so the camera buffer goes straight back) ---
        xSemaphoreTake(s_cam_lock, portMAX_DELAY);
        camera_fb_t *fb = esp_camera_fb_get();
        bool ok = fb && fb->width == FRAME_W && fb->height == FRAME_H && fb->len == FRAME_W * FRAME_H * 2;
        if (ok) memcpy(frame, fb->buf, fb->len);
        if (fb) esp_camera_fb_return(fb);
        xSemaphoreGive(s_cam_lock);

        if (!ok) {
            if (++cam_fails == CAMERA_FAIL_LIMIT) {
                ESP_LOGE(TAG, "camera stopped sending frames");
                log_event(access_on_camera_fault(&s_ctrl), -1, 0);
            }
        } else if (cam_fails > 0) {
            if (cam_fails >= CAMERA_FAIL_LIMIT) log_event(access_on_camera_ok(&s_ctrl, now), -1, 0);
            cam_fails = 0;
        }

        // --- detect, check quality, embed ---
        face_ai_face_t faces[FACE_AI_MAX_FACES];
        int n = 0;
        uint32_t detect_ms = 0, embed_ms = 0;
        const char *hint = NULL;
        bool have_emb = false;
        if (ok) {
            int64_t t0 = esp_timer_get_time();
            n = face_ai_detect(frame, FRAME_W, FRAME_H, faces, FACE_AI_MAX_FACES);
            detect_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
            if (n > 0) hint = quality_hint(&faces[0]);
            if (n > 0 && !hint) {
                t0 = esp_timer_get_time();
                have_emb = face_ai_embed(frame, FRAME_W, FRAME_H, &faces[0], emb) == ESP_OK;
                embed_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
            }
        }

        // --- enroll or recognize ---
        if (en.active) {
            if (have_emb) {
                float sim = en.count ? face_ai_similarity(emb, en.samples) : 1.0f;
                if (sim >= ENROLL_MIN_SIMILARITY) {
                    memcpy(en.samples + en.count * FACE_AI_EMB_LEN, emb, FACE_AI_EMB_LEN * sizeof(float));
                    en.count++;
                    ESP_LOGI(TAG, "enroll sample %d/%d (similarity to first %.2f)", en.count,
                             ENROLL_SAMPLES, sim);
                } else {
                    ESP_LOGW(TAG, "enroll sample rejected: looks like a different face (%.2f)", sim);
                }
                if (en.count == ENROLL_SAMPLES) {
                    finish_enroll(&en, result, sizeof(result));
                    result_banner = strncmp(result, "Enrolled", 8) == 0 ? "granted" : "denied";
                    result_until = now + SHOW_RESULT_MS;
                }
            }
            if (en.active && (uint32_t)(now - en.started_ms) > ENROLL_TIMEOUT_MS) {
                en.active = false;
                snprintf(result, sizeof(result), "Enrollment timed out, try again");
                ESP_LOGW(TAG, "%s", result);
                result_banner = "denied";
                result_until = now + SHOW_RESULT_MS;
            }
        } else if (have_emb && face_db_count(s_db) > 0) {
            float score = 0;
            int id = face_db_match(s_db, emb, &score);
            last_score = score;
            printf("SCORE,%lu,%s,%.3f,%.2f\n", (unsigned long)now, face_db_name(s_db, id) ?: "none",
                   score, faces[0].score);

            int dec_id = -1;
            float dec_score = 0;
            recog_decision_t d = recog_policy_on_face(&s_policy, id, score, now, &dec_id, &dec_score);
            if (d != RECOG_NONE) {
                access_event_t evt = access_on_face(&s_ctrl, dec_id, dec_score, now);
                log_event(evt, dec_id, dec_score);
                const char *nm = face_db_name(s_db, dec_id);
                snprintf(last_name, sizeof(last_name), "%s", (d == RECOG_GRANT && nm) ? nm : "");
                if (evt == ACCESS_EVT_GRANTED) {
                    ESP_LOGI(TAG, "ACCESS GRANTED: %s (%.2f)", nm ? nm : "?", dec_score);
                } else {
                    snprintf(result, sizeof(result), "%s (%.2f)",
                             evt == ACCESS_EVT_DENIED_LOCKOUT ? "Locked out" : "Not recognized", dec_score);
                    ESP_LOGW(TAG, "ACCESS DENIED: %s, closest %s", access_event_name(evt), nm ? nm : "none");
                    result_banner = "denied";
                    result_until = now + SHOW_RESULT_MS;
                }
            }
        } else {
            recog_policy_on_no_face(&s_policy, now);
        }

        // --- what to show ---
        char msg[DOORLOCK_MSG_LEN];
        const char *banner = "locked";
        bool show_result = (int32_t)(result_until - now) > 0;
        if (en.active) {
            banner = "enrolling";
            snprintf(msg, sizeof(msg), "Enrolling %s: %d/%d, look at the camera%s%s", en.name, en.count,
                     ENROLL_SAMPLES, hint ? " - " : "", hint ? hint : "");
        } else if (s_ctrl.state == ACCESS_CAMERA_ERROR) {
            banner = "error";
            snprintf(msg, sizeof(msg), "Camera error - door stays locked");
        } else if (s_ctrl.state == ACCESS_LOCKOUT) {
            banner = "lockout";
            int secs = (int)((int32_t)(s_ctrl.lockout_until - now) / 1000) + 1;
            snprintf(msg, sizeof(msg), "Too many failed attempts. Try again in %d s", secs > 0 ? secs : 0);
        } else if (s_ctrl.state == ACCESS_UNLOCKED) {
            banner = "granted";
            snprintf(msg, sizeof(msg), "Welcome, %s", last_name[0] ? last_name : "user");
        } else if (show_result) {
            banner = result_banner ? result_banner : "locked";
            snprintf(msg, sizeof(msg), "%s", result);
        } else if (face_db_count(s_db) == 0) {
            snprintf(msg, sizeof(msg), "No faces enrolled. Press button 47 to enroll.");
        } else if (n > 0 && hint) {
            snprintf(msg, sizeof(msg), "%s", hint);
        } else if (recog_policy_progress(&s_policy) > 0) {
            snprintf(msg, sizeof(msg), "Checking...");
        } else {
            snprintf(msg, sizeof(msg), "Locked. Look at the camera.");
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        doorlock_status_t *st = &s_status;
        st->state = s_ctrl.state;
        st->banner = banner;
        memcpy(st->message, msg, sizeof(msg));
        memcpy(st->name, last_name, sizeof(last_name));
        st->score = last_score;
        st->lock_open = s_lock_open;
        st->enrolling = en.active;
        st->enroll_count = en.count;
        st->enroll_needed = ENROLL_SAMPLES;
        st->n_faces = n;
        memcpy(st->faces, faces, sizeof(face_ai_face_t) * (n > 0 ? n : 0));
        st->face_ok = n > 0 && !hint;
        st->detect_ms = detect_ms;
        st->embed_ms = embed_ms;
        st->threshold = s_ctrl.cfg.match_threshold;
        st->n_users = 0;
        for (int i = 0; i < FACE_DB_MAX_USERS; i++) {
            if (!s_db->rec[i].used) continue;
            st->user_ids[st->n_users] = s_db->rec[i].id;
            memcpy(st->user_names[st->n_users], s_db->rec[i].name, FACE_NAME_LEN);
            st->n_users++;
        }
        xSemaphoreGive(s_lock);

        vTaskDelay(ok ? 1 : pdMS_TO_TICKS(100));
    }
}

// ---------- button ----------

// Short press: enroll (owner name, or the next "Guest N"). Hold 5 s: delete all.
static void button_task(void *arg)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
    vTaskDelay(pdMS_TO_TICKS(50));
    const int idle = gpio_get_level(BUTTON_GPIO);  // works whether the button pulls up or down

    uint32_t pressed_at = 0;
    bool down = false, cleared = false;
    while (1) {
        bool now_down = gpio_get_level(BUTTON_GPIO) != idle;
        uint32_t now = now_ms();
        if (now_down && !down) {
            pressed_at = now;
            cleared = false;
        } else if (now_down && !cleared && now - pressed_at >= CLEAR_HOLD_MS) {
            cleared = true;
            doorlock_request_clear();
        } else if (!now_down && down && !cleared && now - pressed_at >= 30) {
            doorlock_request_enroll(NULL);
        }
        down = now_down;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// ---------- web page ----------

extern const char page_start[] asm("_binary_doorlock_page_html_start");

static esp_err_t status_handler(httpd_req_t *req)
{
    static doorlock_status_t st;  // big; only the web server task uses it
    doorlock_get_status(&st);

    char *json = malloc(2048);
    if (!json) return httpd_resp_send_500(req);
    int len = snprintf(json, 2048,
                       "{\"state\":\"%s\",\"banner\":\"%s\",\"message\":\"%s\",\"name\":\"%s\","
                       "\"score\":%.3f,\"thr\":%.2f,\"lock_open\":%s,\"enrolling\":%s,"
                       "\"enroll_count\":%d,\"enroll_needed\":%d,\"detect_ms\":%lu,\"embed_ms\":%lu,"
                       "\"face_ok\":%s,\"faces\":[",
                       access_state_name(st.state), st.banner ? st.banner : "locked", st.message, st.name,
                       st.score, st.threshold, st.lock_open ? "true" : "false", st.enrolling ? "true" : "false",
                       st.enroll_count, st.enroll_needed, (unsigned long)st.detect_ms,
                       (unsigned long)st.embed_ms, st.face_ok ? "true" : "false");
    for (int i = 0; i < st.n_faces && len < 1800; i++) {
        const face_ai_face_t *f = &st.faces[i];
        len += snprintf(json + len, 2048 - len, "%s{\"x0\":%d,\"y0\":%d,\"x1\":%d,\"y1\":%d,\"score\":%.2f}",
                        i ? "," : "", f->x0, f->y0, f->x1, f->y1, f->score);
    }
    len += snprintf(json + len, 2048 - len, "],\"users\":[");
    for (int i = 0; i < st.n_users && len < 1980; i++) {
        len += snprintf(json + len, 2048 - len, "%s{\"id\":%d,\"name\":\"%s\"}", i ? "," : "",
                        st.user_ids[i], st.user_names[i]);
    }
    snprintf(json + len, 2048 - len, "]}");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return err;
}

// POST /enroll, body = the name (plain text, may be empty)
static esp_err_t enroll_handler(httpd_req_t *req)
{
    char body[FACE_NAME_LEN * 2] = "";
    int len = req->content_len < sizeof(body) - 1 ? (int)req->content_len : (int)sizeof(body) - 1;
    if (len > 0 && httpd_req_recv(req, body, len) <= 0) return httpd_resp_send_500(req);
    body[len > 0 ? len : 0] = '\0';
    bool ok = doorlock_request_enroll(body);
    return httpd_resp_sendstr(req, ok ? "ok" : "busy");
}

// POST /delete?id=N
static esp_err_t delete_handler(httpd_req_t *req)
{
    char q[32], v[8];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK ||
        httpd_query_key_value(q, "id", v, sizeof(v)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing id");
    }
    bool ok = doorlock_request_delete(atoi(v));
    return httpd_resp_sendstr(req, ok ? "ok" : "busy");
}

// ---------- start ----------

void doorlock_app_run(void)
{
    ESP_LOGI(TAG, "door lock starting");
    s_cam_lock = xSemaphoreCreateMutex();
    s_lock = xSemaphoreCreateMutex();
    s_status.banner = "locked";
    s_status.score = -2;
    snprintf(s_status.message, sizeof(s_status.message), "Starting...");

    access_config_t cfg;
    access_default_config(&cfg);
    cfg.match_threshold = CONFIG_DOORLOCK_MATCH_THRESHOLD_PCT / 100.0f;
    cfg.unlock_ms = CONFIG_DOORLOCK_UNLOCK_SECONDS * 1000u;
    access_init(&s_ctrl, &cfg);

    recog_policy_cfg_t pcfg;
    recog_policy_default_config(&pcfg, cfg.match_threshold);
    recog_policy_init(&s_policy, &pcfg);

    s_db = heap_caps_calloc(1, sizeof(face_db_t), MALLOC_CAP_SPIRAM);
    if (!s_db) {
        ESP_LOGE(TAG, "out of memory for the face database");
        return;
    }
    face_db_init(s_db);
    if (face_store_load(s_db) == ESP_OK) {
        ESP_LOGI(TAG, "loaded %d enrolled face(s) from flash", face_db_count(s_db));
    } else {
        ESP_LOGI(TAG, "no enrolled faces yet: press the button (or use the web page) to enroll");
    }
    ESP_LOGI(TAG, "match threshold %.2f, unlock %d s, lockout after %d failures",
             cfg.match_threshold, CONFIG_DOORLOCK_UNLOCK_SECONDS, cfg.max_failures);
#if CONFIG_DOORLOCK_SERVO
    // Starts in the locked position; the door stays locked even if the rest fails
    if (lock_servo_init() != ESP_OK) ESP_LOGE(TAG, "servo did not start");
#endif
    set_lock(false);

    if (camera_hw_init() != ESP_OK) {
        ESP_LOGE(TAG, "door lock stopped: camera did not start. Door stays locked.");
        return;
    }

#if CONFIG_DOORLOCK_LCD
    if (lcd_ui_start(s_cam_lock) != ESP_OK) ESP_LOGE(TAG, "LCD did not start; continuing without it");
#endif

    // Models run on core 1; Wi-Fi and the web server mostly use core 0
    xTaskCreatePinnedToCore(recognition_task, "recognize", 20480, NULL, 4, NULL, 1);
    xTaskCreate(button_task, "button", 3072, NULL, 5, NULL);

    static const net_route_t routes[] = {
        {"/status", HTTP_GET, status_handler},
        {"/enroll", HTTP_POST, enroll_handler},
        {"/delete", HTTP_POST, delete_handler},
    };
    net_preview_start(s_cam_lock, page_start, routes, 3);
}
