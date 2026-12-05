idf_component_register(SRCS "main.c" "camera_test.c"
                       INCLUDE_DIRS "."
                       REQUIRES access_ctrl face_db access_log esp_timer camera_hw face_ai
                                esp_wifi esp_netif esp_event esp_http_server nvs_flash)
