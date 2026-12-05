#include "camera_hw.h"

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "camera_hw";

// FireBeetle 2 ESP32-S3 camera connector. Matches the DFRobot wiki and the
// CAMERA_MODEL_DFRobot_FireBeetle2_ESP32S3 pins in Arduino's CameraWebServer.
#define CAM_PIN_SDA   1   // camera I2C, shared with the AXP313A power chip
#define CAM_PIN_SCL   2
#define CAM_PIN_XCLK  45
#define CAM_PIN_VSYNC 6
#define CAM_PIN_HREF  42
#define CAM_PIN_PCLK  5
#define CAM_PIN_Y9    48
#define CAM_PIN_Y8    46
#define CAM_PIN_Y7    8
#define CAM_PIN_Y6    7
#define CAM_PIN_Y5    4
#define CAM_PIN_Y4    41
#define CAM_PIN_Y3    40
#define CAM_PIN_Y2    39

#define CAM_I2C_PORT  I2C_NUM_0
#define AXP313A_ADDR  0x36

static esp_err_t axp_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    esp_err_t err = i2c_master_transmit(dev, buf, sizeof(buf), 100);
    vTaskDelay(pdMS_TO_TICKS(100));
    return err;
}

// Board v1.0 powers the camera through an AXP313A that starts with the camera
// supplies off. Board v1.1 and later don't have it and the camera is always
// powered, so a missing chip is fine.
static esp_err_t camera_power_on(i2c_master_bus_handle_t bus)
{
    if (i2c_master_probe(bus, AXP313A_ADDR, 100) != ESP_OK) {
        ESP_LOGI(TAG, "no AXP313A found (board v1.1 or later): camera power is always on");
        return ESP_OK;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = AXP313A_ADDR,
        .scl_speed_hz = 100000,
    };
    i2c_master_dev_handle_t dev;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev_cfg, &dev), TAG, "add AXP313A");

    // Same register writes as DFRobot's AXP313A library, enableCameraPower(OV2640)
    esp_err_t err = axp_write(dev, 0x00, 0x04);
    if (err == ESP_OK) err = axp_write(dev, 0x10, 0x19);  // turn on the camera LDOs
    if (err == ESP_OK) err = axp_write(dev, 0x16, 7);     // ALDO: 1.2 V
    if (err == ESP_OK) err = axp_write(dev, 0x17, 22);    // DLDO: 2.7 V
    i2c_master_bus_rm_device(dev);

    if (err == ESP_OK) ESP_LOGI(TAG, "camera power on (AXP313A)");
    return err;
}

esp_err_t camera_hw_init(void)
{
    // The camera driver reuses this I2C bus (sccb_i2c_port below), so it
    // stays open after the power chip is set up.
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = CAM_I2C_PORT,
        .sda_io_num = CAM_PIN_SDA,
        .scl_io_num = CAM_PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &bus), TAG, "camera I2C bus");
    ESP_RETURN_ON_ERROR(camera_power_on(bus), TAG, "camera power (AXP313A)");
    vTaskDelay(pdMS_TO_TICKS(100));  // let the supplies settle

    camera_config_t cfg = {
        .pin_pwdn = -1,
        .pin_reset = -1,
        .pin_xclk = CAM_PIN_XCLK,
        .pin_sccb_sda = -1,  // -1: use the I2C bus opened above
        .pin_sccb_scl = -1,
        .sccb_i2c_port = CAM_I2C_PORT,
        .pin_d7 = CAM_PIN_Y9,
        .pin_d6 = CAM_PIN_Y8,
        .pin_d5 = CAM_PIN_Y7,
        .pin_d4 = CAM_PIN_Y6,
        .pin_d3 = CAM_PIN_Y5,
        .pin_d2 = CAM_PIN_Y4,
        .pin_d1 = CAM_PIN_Y3,
        .pin_d0 = CAM_PIN_Y2,
        .pin_vsync = CAM_PIN_VSYNC,
        .pin_href = CAM_PIN_HREF,
        .pin_pclk = CAM_PIN_PCLK,

        // XCLK uses LEDC timer 0 / channel 0. The servo must use a different
        // LEDC timer and channel.
        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,

        .pixel_format = CAMERA_HW_PIXEL_FORMAT,
        .frame_size = CAMERA_HW_FRAME_SIZE,
        .jpeg_quality = 12,  // unused for RGB565
        .fb_count = 2,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,  // always hand out the newest frame
    };

    esp_err_t err = esp_camera_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "camera init failed (%s). Check the camera ribbon cable is seated "
                      "and the right way round, then power cycle the board.",
                 esp_err_to_name(err));
        return err;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (s) ESP_LOGI(TAG, "camera ready: sensor PID 0x%04x, 320x240 RGB565", s->id.PID);
    return ESP_OK;
}
