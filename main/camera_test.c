// Camera bring-up test, plus (in "Face detection test" mode) on-board face AI.
//
// 1. Grabs frames continuously and prints size, frame rate and average
//    brightness to the serial monitor every 2 s. Cover the lens and the
//    brightness should drop close to 0.
// 2. If Wi-Fi is set in menuconfig ("Door lock" menu), serves a live preview:
//    open http://<board-ip>/ in a browser, or /capture for one JPEG.
// 3. Face detection test mode: a second task runs face detection and the face
//    embedding model on the newest frame, prints boxes, scores and timing, and
//    the preview page draws the box. /faces returns the latest result as JSON.
#include "camera_test.h"

#include <stdlib.h>
#include <string.h>

#include "camera_hw.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "img_converters.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#if CONFIG_DOORLOCK_APP_FACE_TEST
#include <stdio.h>

#include "esp_heap_caps.h"
#include "face_ai.h"
#endif

static const char *TAG = "camera_test";

// The stats loop and the web server both take frames, one at a time
static SemaphoreHandle_t s_cam_lock;
static httpd_handle_t s_server;

// ---------- frame stats over serial ----------

// Average brightness 0-255, sampling every 4th pixel. esp32-camera stores
// RGB565 high byte first.
static uint8_t mean_brightness(const camera_fb_t *fb)
{
    const uint8_t *p = fb->buf;
    size_t pixels = fb->len / 2;
    uint32_t sum = 0, n = 0;
    for (size_t i = 0; i < pixels; i += 4) {
        uint16_t px = (uint16_t)(p[2 * i] << 8) | p[2 * i + 1];
        uint32_t r = ((px >> 11) & 0x1F) << 3;
        uint32_t g = ((px >> 5) & 0x3F) << 2;
        uint32_t b = (px & 0x1F) << 3;
        sum += (r * 77 + g * 150 + b * 29) >> 8;
        n++;
    }
    return n ? (uint8_t)(sum / n) : 0;
}

static void stats_task(void *arg)
{
    uint32_t frames = 0, failures = 0;
    int64_t window_start = esp_timer_get_time();

    while (1) {
        xSemaphoreTake(s_cam_lock, portMAX_DELAY);
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) {
            xSemaphoreGive(s_cam_lock);
            failures++;
            ESP_LOGW(TAG, "no frame from camera (%lu in a row)", (unsigned long)failures);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        failures = 0;
        frames++;

        int64_t now = esp_timer_get_time();
        if (now - window_start >= 2000000) {
            float fps = frames * 1e6f / (float)(now - window_start);
            ESP_LOGI(TAG, "frame %ux%u, %u bytes, %.1f fps, brightness %u/255",
                     fb->width, fb->height, (unsigned)fb->len, fps, mean_brightness(fb));
            frames = 0;
            window_start = now;
        }
        esp_camera_fb_return(fb);
        xSemaphoreGive(s_cam_lock);
        vTaskDelay(1);  // let the web server get a turn
    }
}

#if CONFIG_DOORLOCK_APP_FACE_TEST
// ---------- face AI ----------

typedef struct {
    int n;
    face_ai_face_t faces[FACE_AI_MAX_FACES];
    uint32_t detect_ms;
    uint32_t embed_ms;
    float same_face_sim;  // similarity to the previous frame's face, -2 if none
    uint32_t seq;         // counts processed frames
} face_status_t;

static face_status_t s_face = {.same_face_sim = -2};
static SemaphoreHandle_t s_face_lock;

static void face_task(void *arg)
{
    const int w = 320, h = 240;  // CAMERA_HW_FRAME_SIZE
    uint8_t *frame = heap_caps_malloc(w * h * 2, MALLOC_CAP_SPIRAM);
    float *emb = heap_caps_malloc(FACE_AI_EMB_LEN * sizeof(float), MALLOC_CAP_SPIRAM);
    float *prev = heap_caps_malloc(FACE_AI_EMB_LEN * sizeof(float), MALLOC_CAP_SPIRAM);
    if (!frame || !emb || !prev || face_ai_init() != ESP_OK) {
        ESP_LOGE(TAG, "face AI could not start");
        vTaskDelete(NULL);
        return;
    }
    bool have_prev = false;
    int64_t last_no_face_log = 0;

    while (1) {
        // Copy the newest frame so the camera buffer goes straight back and
        // the preview keeps running while the models work on the copy.
        xSemaphoreTake(s_cam_lock, portMAX_DELAY);
        camera_fb_t *fb = esp_camera_fb_get();
        bool ok = fb && fb->width == w && fb->height == h && fb->len == (size_t)(w * h * 2);
        if (ok) memcpy(frame, fb->buf, fb->len);
        if (fb) esp_camera_fb_return(fb);
        xSemaphoreGive(s_cam_lock);
        if (!ok) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        face_ai_face_t faces[FACE_AI_MAX_FACES];
        int64_t t0 = esp_timer_get_time();
        int n = face_ai_detect(frame, w, h, faces, FACE_AI_MAX_FACES);
        uint32_t detect_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);

        uint32_t embed_ms = 0;
        float sim = -2;
        if (n > 0 && faces[0].has_kp) {
            t0 = esp_timer_get_time();
            if (face_ai_embed(frame, w, h, &faces[0], emb) == ESP_OK) {
                embed_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
                if (have_prev) sim = face_ai_similarity(emb, prev);
                memcpy(prev, emb, FACE_AI_EMB_LEN * sizeof(float));
                have_prev = true;
            }
        } else {
            have_prev = false;
        }

        if (n > 0) {
            const face_ai_face_t *f = &faces[0];
            char sim_txt[40] = "";
            if (sim > -2) snprintf(sim_txt, sizeof(sim_txt), ", vs last frame %.2f", sim);
            ESP_LOGI(TAG, "%d face(s): box (%d,%d)-(%d,%d) %dx%d, score %.2f | detect %lu ms, embed %lu ms%s",
                     n, f->x0, f->y0, f->x1, f->y1, f->x1 - f->x0, f->y1 - f->y0, f->score,
                     (unsigned long)detect_ms, (unsigned long)embed_ms, sim_txt);
        } else if (esp_timer_get_time() - last_no_face_log > 2000000) {
            ESP_LOGI(TAG, "no face (detect %lu ms)", (unsigned long)detect_ms);
            last_no_face_log = esp_timer_get_time();
        }

        xSemaphoreTake(s_face_lock, portMAX_DELAY);
        s_face.n = n;
        memcpy(s_face.faces, faces, sizeof(faces));
        s_face.detect_ms = detect_ms;
        s_face.embed_ms = embed_ms;
        s_face.same_face_sim = sim;
        s_face.seq++;
        xSemaphoreGive(s_face_lock);

        vTaskDelay(1);
    }
}

static esp_err_t faces_handler(httpd_req_t *req)
{
    face_status_t st;
    xSemaphoreTake(s_face_lock, portMAX_DELAY);
    st = s_face;
    xSemaphoreGive(s_face_lock);

    char json[160 + FACE_AI_MAX_FACES * 64];
    int len = snprintf(json, sizeof(json), "{\"w\":320,\"h\":240,\"seq\":%lu,\"detect_ms\":%lu,\"embed_ms\":%lu,\"sim\":%.3f,\"faces\":[",
                       (unsigned long)st.seq, (unsigned long)st.detect_ms, (unsigned long)st.embed_ms,
                       st.same_face_sim);
    for (int i = 0; i < st.n && len < (int)sizeof(json) - 64; i++) {
        const face_ai_face_t *f = &st.faces[i];
        len += snprintf(json + len, sizeof(json) - len, "%s{\"x0\":%d,\"y0\":%d,\"x1\":%d,\"y1\":%d,\"score\":%.2f}",
                        i ? "," : "", f->x0, f->y0, f->x1, f->y1, f->score);
    }
    snprintf(json + len, sizeof(json) - len, "]}");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}
#endif  // CONFIG_DOORLOCK_APP_FACE_TEST

// ---------- web preview ----------

// Live preview. In face test mode the page also polls /faces and draws the
// box; in camera-only mode /faces doesn't exist and the overlay stays empty.
static const char INDEX_HTML[] =
    "<!DOCTYPE html><html><head><meta name=viewport content='width=device-width'>"
    "<title>Door lock camera</title></head>"
    "<body style='background:#111;color:#eee;font-family:sans-serif;text-align:center'>"
    "<h3>Door lock camera test</h3>"
    "<div style='position:relative;display:inline-block;width:640px;max-width:100%'>"
    "<img id=f src='/capture' style='width:100%;display:block'>"
    "<canvas id=c width=320 height=240 style='position:absolute;left:0;top:0;width:100%;height:100%'></canvas>"
    "</div><p id=t></p><p id=a style='font-size:1.2em'></p><script>"
    "const f=document.getElementById('f'),t=document.getElementById('t'),a=document.getElementById('a'),"
    "x=document.getElementById('c').getContext('2d');let n=0,s=Date.now();"
    "f.onload=()=>{n++;t.textContent=(n*1000/(Date.now()-s)).toFixed(1)+' frames/s in browser';"
    "setTimeout(()=>f.src='/capture?'+Date.now(),50)};"
    "f.onerror=()=>setTimeout(()=>f.src='/capture?'+Date.now(),1000);"
    "async function poll(){try{const r=await fetch('/faces');if(r.ok){const d=await r.json();"
    "x.clearRect(0,0,320,240);x.lineWidth=2;x.font='12px sans-serif';"
    "d.faces.forEach((b,i)=>{x.strokeStyle=i?'#fc0':'#0f0';x.fillStyle=x.strokeStyle;"
    "x.strokeRect(b.x0,b.y0,b.x1-b.x0,b.y1-b.y0);x.fillText(b.score.toFixed(2),b.x0+2,b.y0>12?b.y0-3:b.y1+12)});"
    "a.textContent=d.faces.length?('Face found | detect '+d.detect_ms+' ms, embed '+d.embed_ms+' ms'"
    "+(d.sim>-2?' | same face as last frame: '+d.sim.toFixed(2):'')):'No face | detect '+d.detect_ms+' ms'}}"
    "catch(e){}setTimeout(poll,250)}poll();"
    "</script></body></html>";

static esp_err_t index_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t capture_handler(httpd_req_t *req)
{
    uint8_t *jpg = NULL;
    size_t jpg_len = 0;

    xSemaphoreTake(s_cam_lock, portMAX_DELAY);
    camera_fb_t *fb = esp_camera_fb_get();
    bool ok = fb && frame2jpg(fb, 80, &jpg, &jpg_len);  // the GC2145 has no JPEG mode
    if (fb) esp_camera_fb_return(fb);
    xSemaphoreGive(s_cam_lock);

    if (!ok) {
        free(jpg);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "camera capture failed");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, (const char *)jpg, jpg_len);
    free(jpg);
    return err;
}

static void start_web_server(void)
{
    if (s_server) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;  // JPEG encoding needs more than the default
    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "web server failed to start");
        return;
    }
    const httpd_uri_t index_uri = {.uri = "/", .method = HTTP_GET, .handler = index_handler};
    const httpd_uri_t capture_uri = {.uri = "/capture", .method = HTTP_GET, .handler = capture_handler};
    httpd_register_uri_handler(s_server, &index_uri);
    httpd_register_uri_handler(s_server, &capture_uri);
#if CONFIG_DOORLOCK_APP_FACE_TEST
    const httpd_uri_t faces_uri = {.uri = "/faces", .method = HTTP_GET, .handler = faces_handler};
    httpd_register_uri_handler(s_server, &faces_uri);
#endif
}

// ---------- Wi-Fi ----------

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d), retrying. The ESP32 only sees 2.4 GHz "
                      "networks, and can't join school/enterprise Wi-Fi.", d->reason);
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        start_web_server();
        ESP_LOGI(TAG, "*** Camera preview: open http://" IPSTR "/ in a browser on the same network ***",
                 IP2STR(&e->ip_info.ip));
    }
}

static void wifi_start(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    wifi_config_t wc = {0};
    strncpy((char *)wc.sta.ssid, CONFIG_DOORLOCK_WIFI_SSID, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, CONFIG_DOORLOCK_WIFI_PASSWORD, sizeof(wc.sta.password) - 1);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "connecting to Wi-Fi \"%s\"...", CONFIG_DOORLOCK_WIFI_SSID);
}

// ---------- entry ----------

void camera_test_run(void)
{
    ESP_LOGI(TAG, "camera test starting");
    s_cam_lock = xSemaphoreCreateMutex();

    if (camera_hw_init() != ESP_OK) {
        ESP_LOGE(TAG, "camera test stopped: camera did not start");
        return;
    }

    xTaskCreate(stats_task, "cam_stats", 4096, NULL, 5, NULL);

#if CONFIG_DOORLOCK_APP_FACE_TEST
    // Models run on core 1; Wi-Fi and the web server mostly use core 0
    s_face_lock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(face_task, "face_ai", 16384, NULL, 4, NULL, 1);
#endif

    if (strlen(CONFIG_DOORLOCK_WIFI_SSID) > 0) {
        wifi_start();
    } else {
        ESP_LOGW(TAG, "Wi-Fi not set, so no browser preview. Set it in menuconfig under "
                      "\"Door lock\" to see the picture.");
    }
}
