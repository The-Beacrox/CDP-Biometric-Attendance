#include <stdbool.h>
#include <stdint.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"

#include "board_pins.h"
#include "led_status.h"

static const char *TAG = "led_status";
static led_strip_handle_t s_strip;
static bool s_ready;
static TickType_t s_flash_until;
static uint8_t s_flash_color[3];
static uint8_t s_current_color[3] = {1, 2, 3};

static void apply_color(uint8_t red, uint8_t green, uint8_t blue)
{
    if (!s_ready) {
        return;
    }
    if (red == s_current_color[0] && green == s_current_color[1] && blue == s_current_color[2]) {
        return;
    }
    s_current_color[0] = red;
    s_current_color[1] = green;
    s_current_color[2] = blue;
    if (red == 0 && green == 0 && blue == 0) {
        led_strip_clear(s_strip);
        return;
    }
    led_strip_set_pixel(s_strip, 0, red, green, blue);
    led_strip_refresh(s_strip);
}

void led_status_init(void)
{
    const led_strip_config_t strip_config = {
        .strip_gpio_num = CDP_WS2812_GPIO,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags.invert_out = false,
    };
    const led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .flags.with_dma = false,
    };
    if (led_strip_new_rmt_device(&strip_config, &rmt_config, &s_strip) != ESP_OK) {
        ESP_LOGE(TAG, "WS2812 driver init failed");
        return;
    }
    s_ready = true;
    led_strip_clear(s_strip);
    ESP_LOGI(TAG, "WS2812 status LED ready on GPIO%d", CDP_WS2812_GPIO);
}

void led_status_flash(uint8_t red, uint8_t green, uint8_t blue, uint32_t duration_ms)
{
    if (!s_ready) {
        return;
    }
    s_flash_color[0] = red;
    s_flash_color[1] = green;
    s_flash_color[2] = blue;
    s_flash_until = xTaskGetTickCount() + pdMS_TO_TICKS(duration_ms);
    apply_color(red, green, blue);
}

void led_status_update(bool scanning, bool sleeping)
{
    if (!s_ready) {
        return;
    }
    if (s_flash_until != 0) {
        if (xTaskGetTickCount() < s_flash_until) {
            apply_color(s_flash_color[0], s_flash_color[1], s_flash_color[2]);
            return;
        }
        s_flash_until = 0;
    }
    if (sleeping) {
        apply_color(0, 0, 0);
    } else if (scanning) {
        apply_color(0, 40, 40);
    } else {
        apply_color(0, 0, 20);
    }
}
