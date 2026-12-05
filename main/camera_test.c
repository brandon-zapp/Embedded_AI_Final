// Camera bring-up test: no display, servo or face model needed.
//
// 1. Grabs frames continuously and prints size, frame rate and average
//    brightness to the serial monitor every 2 s. Cover the lens and the
//    brightness should drop close to 0.
// 2. If Wi-Fi is set in menuconfig ("Door lock" menu), serves a live preview:
//    open http://<board-ip>/ in a browser, or /capture for one JPEG.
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

// ---------- web preview ----------

static const char INDEX_HTML[] =
    "<!DOCTYPE html><html><head><meta name=viewport content='width=device-width'>"
    "<title>Door lock camera</title></head>"
    "<body style='background:#111;color:#eee;font-family:sans-serif;text-align:center'>"
    "<h3>Door lock camera test</h3>"
    "<img id=f src='/capture' style='width:640px;max-width:100%;image-rendering:pixelated'>"
    "<p id=t></p><script>"
    "const f=document.getElementById('f'),t=document.getElementById('t');let n=0,s=Date.now();"
    "f.onload=()=>{n++;t.textContent=(n*1000/(Date.now()-s)).toFixed(1)+' frames/s in browser';"
    "setTimeout(()=>f.src='/capture?'+Date.now(),50)};"
    "f.onerror=()=>setTimeout(()=>f.src='/capture?'+Date.now(),1000);"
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

    if (strlen(CONFIG_DOORLOCK_WIFI_SSID) > 0) {
        wifi_start();
    } else {
        ESP_LOGW(TAG, "Wi-Fi not set, so no browser preview. Set it in menuconfig under "
                      "\"Door lock\" to see the picture.");
    }
}
