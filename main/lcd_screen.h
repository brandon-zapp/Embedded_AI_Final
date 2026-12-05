// Draws the door lock screen into a 320x240 RGB565 frame buffer.
// No hardware calls, so the layout can be previewed on a PC.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "doorlock_app.h"

#define LCD_W 320
#define LCD_H 240

// fb and camera are LCD_W x LCD_H pixels in RGB565, high byte first (the
// byte order of both the camera and the ST7789). camera may be NULL.
// mirror flips the camera image (and face boxes) left-right, like a mirror.
void lcd_screen_compose(uint16_t *fb, const uint16_t *camera, bool mirror, const doorlock_status_t *st);
