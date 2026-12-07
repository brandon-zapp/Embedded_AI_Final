#include "lock_servo.h"

#include "sdkconfig.h"

#if CONFIG_DOORLOCK_SERVO  // the whole file: the pin and angle settings only exist when it is on

#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "servo";

#define SERVO_TIMER    LEDC_TIMER_1    // timer 0 drives the camera clock
#define SERVO_CHANNEL  LEDC_CHANNEL_1  // channel 0 too
#define SERVO_MODE     LEDC_LOW_SPEED_MODE
#define SERVO_HZ       50
#define SERVO_BITS     LEDC_TIMER_14_BIT
#define PERIOD_US      (1000000 / SERVO_HZ)

// Standard hobby-servo range: 0 degrees = 500 us pulse, 180 degrees = 2500 us.
// Most 9 g servos travel about 180 degrees over this range; some stop short
// at the ends, so keep the angles away from 0 and 180 if it buzzes there.
#define PULSE_MIN_US 500
#define PULSE_MAX_US 2500

static bool s_ready;

static uint32_t angle_to_duty(int angle)
{
    if (angle < 0) angle = 0;
    if (angle > 180) angle = 180;
    uint32_t us = PULSE_MIN_US + (uint32_t)angle * (PULSE_MAX_US - PULSE_MIN_US) / 180;
    return us * ((1u << SERVO_BITS) - 1) / PERIOD_US;
}

static void move_to(int angle)
{
    ledc_set_duty(SERVO_MODE, SERVO_CHANNEL, angle_to_duty(angle));
    ledc_update_duty(SERVO_MODE, SERVO_CHANNEL);
}

esp_err_t lock_servo_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = SERVO_MODE,
        .duty_resolution = SERVO_BITS,
        .timer_num = SERVO_TIMER,
        .freq_hz = SERVO_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "PWM timer");

    ledc_channel_config_t ch = {
        .gpio_num = CONFIG_DOORLOCK_SERVO_GPIO,
        .speed_mode = SERVO_MODE,
        .channel = SERVO_CHANNEL,
        .timer_sel = SERVO_TIMER,
        .duty = angle_to_duty(CONFIG_DOORLOCK_SERVO_LOCKED_ANGLE),  // locked from the first pulse
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch), TAG, "PWM channel");

    s_ready = true;
    ESP_LOGI(TAG, "servo on GPIO %d: locked %d deg, unlocked %d deg", CONFIG_DOORLOCK_SERVO_GPIO,
             CONFIG_DOORLOCK_SERVO_LOCKED_ANGLE, CONFIG_DOORLOCK_SERVO_UNLOCKED_ANGLE);
    return ESP_OK;
}

void lock_servo_set_open(bool open)
{
    if (!s_ready) return;
    move_to(open ? CONFIG_DOORLOCK_SERVO_UNLOCKED_ANGLE : CONFIG_DOORLOCK_SERVO_LOCKED_ANGLE);
}

#endif  // CONFIG_DOORLOCK_SERVO
