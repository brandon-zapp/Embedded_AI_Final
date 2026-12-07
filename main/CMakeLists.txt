idf_component_register(SRCS "main.c" "camera_test.c" "net_preview.c" "doorlock_app.c" "face_store.c"
                            "lcd_ui.c" "lcd_screen.c" "lcd_font_data.c" "lock_servo.c"
                       INCLUDE_DIRS "."
                       EMBED_TXTFILES "doorlock_page.html"
                       REQUIRES access_ctrl face_db access_log recog_policy esp_timer camera_hw face_ai
                                esp_wifi esp_netif esp_event esp_http_server nvs_flash
                                esp_partition esp_driver_gpio esp_driver_spi esp_driver_ledc esp_lcd esp_rom)
