// Hobby servo that moves the door latch (tested with a Spektrum A334R 9 g).
// 50 Hz PWM from the LEDC peripheral. The camera's clock already uses LEDC
// timer 0 / channel 0, so the servo uses timer 1 / channel 1.
#pragma once

#include <stdbool.h>

#include "esp_err.h"

// Sets up the PWM and moves the servo to the locked angle.
esp_err_t lock_servo_init(void);

// Moves to the unlocked (true) or locked (false) angle.
void lock_servo_set_open(bool open);
