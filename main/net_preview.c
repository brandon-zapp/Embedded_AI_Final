#include "net_preview.h"

#include <stdlib.h>
#include <string.h>

#include "esp_camera.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "img_converters.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "net";

static SemaphoreHandle_t s_cam_lock;
static const char *s_index_html;
static const net_route_t *s_routes;
static int s_n_routes;
static httpd_handle_t s_server;

static esp_err_t index_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, s_index_html, HTTPD_RESP_USE_STRLEN);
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
    cfg.max_uri_handlers = 4 + s_n_routes;
    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "web server failed to start");
        return;
    }
    const httpd_uri_t index_uri = {.uri = "/", .method = HTTP_GET, .handler = index_handler};
    const httpd_uri_t capture_uri = {.uri = "/capture", .method = HTTP_GET, .handler = capture_handler};
    httpd_register_uri_handler(s_server, &index_uri);
    httpd_register_uri_handler(s_server, &capture_uri);
    for (int i = 0; i < s_n_routes; i++) {
        const httpd_uri_t u = {.uri = s_routes[i].uri, .method = s_routes[i].method, .handler = s_routes[i].handler};
        httpd_register_uri_handler(s_server, &u);
    }
}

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
        ESP_LOGI(TAG, "*** Web page: open http://" IPSTR "/ in a browser on the same network ***",
                 IP2STR(&e->ip_info.ip));
    }
}

void net_preview_start(SemaphoreHandle_t cam_lock, const char *index_html,
                       const net_route_t *routes, int n_routes)
{
    s_cam_lock = cam_lock;
    s_index_html = index_html;
    s_routes = routes;
    s_n_routes = n_routes;

    if (strlen(CONFIG_DOORLOCK_WIFI_SSID) == 0) {
        ESP_LOGW(TAG, "Wi-Fi not set, so no web page. Set it in menuconfig under \"Door lock\".");
        return;
    }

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
