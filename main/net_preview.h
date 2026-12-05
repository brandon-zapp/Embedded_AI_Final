// Wi-Fi + small web server shared by the test modes and the door lock app.
#pragma once

#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

typedef struct {
    const char *uri;
    httpd_method_t method;
    esp_err_t (*handler)(httpd_req_t *req);
} net_route_t;

// Joins the Wi-Fi network from menuconfig ("Door lock" menu; skipped if the
// name is empty) and, once connected, serves:
//   /         -> index_html
//   /capture  -> JPEG of the newest camera frame (taken while holding cam_lock)
//   routes    -> extra handlers (the array must stay valid, e.g. static const)
void net_preview_start(SemaphoreHandle_t cam_lock, const char *index_html,
                       const net_route_t *routes, int n_routes);
