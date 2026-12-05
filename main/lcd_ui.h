// 2.0" 320x240 ST7789 LCD (DFRobot DFR0664) on the FireBeetle's GDI connector:
// shows the live camera image, face boxes and the door lock status.
#pragma once

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// Starts the display task (about 8 frames/s). cam_lock guards camera access.
esp_err_t lcd_ui_start(SemaphoreHandle_t cam_lock);
