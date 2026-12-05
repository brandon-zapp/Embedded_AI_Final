#include "lcd_ui.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_camera.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "lcd_screen.h"
#include "sdkconfig.h"

static const char *TAG = "lcd";

// FireBeetle 2 ESP32-S3 GDI connector (DFRobot wiki). FCS (GPIO 7) and BUSY
// (GPIO 4) are also camera pins; this screen doesn't use them, so they're
// left alone.
#define LCD_HOST     SPI2_HOST
#define PIN_SCLK     17
#define PIN_MOSI     15
#define PIN_CS       18
#define PIN_DC       3
#define PIN_RST      38
#define PIN_BL       21  // backlight (same pin as the onboard LED)
#define LCD_SPI_HZ   (40 * 1000 * 1000)
#define BAND_ROWS    16  // rows sent per SPI transfer
#define FRAME_PERIOD pdMS_TO_TICKS(120)

// menuconfig switches (an unset bool option isn't defined at all)
#if CONFIG_DOORLOCK_LCD_MIRROR
#define LCD_MIRROR true
#else
#define LCD_MIRROR false
#endif
#if CONFIG_DOORLOCK_LCD_INVERT_COLORS
#define LCD_INVERT true
#else
#define LCD_INVERT false
#endif
#if CONFIG_DOORLOCK_LCD_BGR
#define LCD_ORDER LCD_RGB_ELEMENT_ORDER_BGR
#else
#define LCD_ORDER LCD_RGB_ELEMENT_ORDER_RGB
#endif

static SemaphoreHandle_t s_cam_lock;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_band_free;  // counts free band buffers
static uint16_t *s_fb, *s_cam, *s_band[2];

static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_band_free, &woken);
    return woken == pdTRUE;
}

// Sends the PSRAM frame buffer in bands through DMA-capable internal RAM
static void push_frame(void)
{
    for (int y = 0; y < LCD_H; y += BAND_ROWS) {
        xSemaphoreTake(s_band_free, portMAX_DELAY);
        uint16_t *band = s_band[(y / BAND_ROWS) & 1];
        memcpy(band, s_fb + y * LCD_W, LCD_W * BAND_ROWS * 2);
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_W, y + BAND_ROWS, band);
    }
}

static void lcd_task(void *arg)
{
    static doorlock_status_t st;
    bool backlight_on = false;
    TickType_t last = xTaskGetTickCount();

    while (1) {
        bool have_cam = false;
        xSemaphoreTake(s_cam_lock, portMAX_DELAY);
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb && fb->width == LCD_W && fb->height == LCD_H && fb->len == LCD_W * LCD_H * 2) {
            memcpy(s_cam, fb->buf, fb->len);
            have_cam = true;
        }
        if (fb) esp_camera_fb_return(fb);
        xSemaphoreGive(s_cam_lock);

        doorlock_get_status(&st);
        lcd_screen_compose(s_fb, have_cam ? s_cam : NULL, LCD_MIRROR, &st);
        push_frame();

        if (!backlight_on) {  // only after the first real frame, so no garbage flashes up
            gpio_set_level(PIN_BL, 1);
            backlight_on = true;
        }
        vTaskDelayUntil(&last, FRAME_PERIOD);
    }
}

esp_err_t lcd_ui_start(SemaphoreHandle_t cam_lock)
{
    s_cam_lock = cam_lock;

    gpio_config_t bl = {.pin_bit_mask = 1ULL << PIN_BL, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&bl);
    gpio_set_level(PIN_BL, 0);

    s_fb = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_SPIRAM);
    s_cam = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_SPIRAM);
    for (int i = 0; i < 2; i++) s_band[i] = heap_caps_malloc(LCD_W * BAND_ROWS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_band_free = xSemaphoreCreateCounting(2, 2);
    if (!s_fb || !s_cam || !s_band[0] || !s_band[1] || !s_band_free) {
        ESP_LOGE(TAG, "out of memory for the display buffers");
        return ESP_ERR_NO_MEM;
    }

    spi_bus_config_t bus = {
        .sclk_io_num = PIN_SCLK,
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_W * BAND_ROWS * 2,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "SPI bus");

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = PIN_CS,
        .dc_gpio_num = PIN_DC,
        .spi_mode = 0,
        .pclk_hz = LCD_SPI_HZ,
        .trans_queue_depth = 4,
        .on_color_trans_done = on_trans_done,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io), TAG, "panel IO");

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_RST,
        .rgb_ele_order = LCD_ORDER,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(io, &panel_cfg, &s_panel), TAG, "ST7789");
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, LCD_INVERT);

    // The panel is 240x320 portrait; swap x/y for 320x240 landscape
    esp_lcd_panel_swap_xy(s_panel, true);
#if CONFIG_DOORLOCK_LCD_ROTATE_180
    esp_lcd_panel_mirror(s_panel, false, true);
#else
    esp_lcd_panel_mirror(s_panel, true, false);
#endif
    esp_lcd_panel_disp_on_off(s_panel, true);

    xTaskCreatePinnedToCore(lcd_task, "lcd", 4096, NULL, 3, NULL, 0);
    ESP_LOGI(TAG, "LCD started (ST7789 320x240, SPI %d MHz)", LCD_SPI_HZ / 1000000);
    return ESP_OK;
}
