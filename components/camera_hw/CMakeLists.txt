idf_component_register(SRCS "camera_hw.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp32-camera
                       PRIV_REQUIRES esp_driver_i2c)
