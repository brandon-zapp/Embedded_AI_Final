// Camera bring-up for the DFRobot FireBeetle 2 ESP32-S3 (DFR0975) and its
// GC2145 camera: powers the camera, then starts esp32-camera in RGB565 QVGA.
#pragma once

#include "esp_camera.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Frame settings used by the door lock: 320x240 matches the display and is
// what the face detection model expects as input.
#define CAMERA_HW_FRAME_SIZE   FRAMESIZE_QVGA
#define CAMERA_HW_PIXEL_FORMAT PIXFORMAT_RGB565

// Turns on camera power (if the board has the AXP313A chip) and initializes
// the camera. After this, use esp_camera_fb_get() / esp_camera_fb_return().
esp_err_t camera_hw_init(void);

#ifdef __cplusplus
}
#endif
