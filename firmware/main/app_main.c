#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "driver/uart.h"
#include "esp_check.h"
#include "esp_camera.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "soc/soc.h"
#include "soc/usb_serial_jtag_reg.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_pins.h"
#include "attendance.h"
#include "face_engine.h"
#include "manual_clock.h"
#include "wifi_time.h"
#include "led_status.h"

static const char *TAG = "cdp_firmware";
static uint8_t last_pcf_state = 0xff;
static int last_touch_state = -1;

#define LCD_HOST              SPI2_HOST
#define LCD_WIDTH             240
#define LCD_HEIGHT            320
#define LCD_FB_PIXELS         (LCD_WIDTH * LCD_HEIGHT)

static esp_lcd_panel_handle_t lcd_panel;
static uint16_t *lcd_framebuffer;
static bool lcd_ready;
static uint8_t selected_menu_item;
static bool as608_online;
static uint32_t as608_baud_rate = CDP_FP_BAUD_RATE;
static bool camera_online;
static bool face_engine_ready;
static i2c_master_bus_handle_t pcf_i2c_bus;
static i2c_master_dev_handle_t pcf8574_device;

typedef enum {
    UI_HOME,
    UI_FACE_READY,
    UI_FINGER_READY,
    UI_MANAGER,
    UI_HISTORY,
    UI_CLEAR_IDS,
    UI_CLEAR_HISTORY,
    UI_FACE_ENROLL,
    UI_FINGER_ENROLL,
    UI_ID_FACE_ENROLL,
    UI_ID_FINGER_PAUSE,
    UI_ID_FINGER_ENROLL,
    UI_OFF,
} ui_state_t;

static ui_state_t ui_state = UI_HOME;
static uint8_t manager_item;
static TickType_t last_face_enroll_attempt;
static TickType_t last_face_check_attempt;
static TickType_t last_preview_time;
static TickType_t transient_message_until;
static uint8_t finger_enroll_stage;
static TickType_t finger_arm_after;
static bool finger_wait_release;
static TickType_t last_button_action;
static uint16_t finger_enroll_id = 1;
static uint16_t combined_enroll_id = 1;
static TickType_t combined_finger_start_after;
static size_t history_index;
static bool wifi_clock_sync_processed;

static void buzzer_beep(uint32_t duration_ms);

static const char *attendance_ui_message(attendance_result_t result)
{
    if (result == ATTENDANCE_RECORDED) {
        return "SCAN SUCCESSFULLY";
    }
    if (result == ATTENDANCE_DUPLICATE) {
        return "DUPLICATE";
    }
    if (result == ATTENDANCE_TIME_UNAVAILABLE) {
        return "CLOCK NOT SET";
    }
    return "SAVE ERROR";
}

typedef struct {
    char character;
    uint8_t columns[5];
} glyph_t;

static const glyph_t glyphs[] = {
    {'A', {0x7e, 0x11, 0x11, 0x11, 0x7e}}, {'B', {0x7f, 0x49, 0x49, 0x49, 0x36}},
    {'C', {0x3e, 0x41, 0x41, 0x41, 0x22}},
    {'D', {0x7f, 0x41, 0x41, 0x22, 0x1c}}, {'E', {0x7f, 0x49, 0x49, 0x49, 0x41}},
    {'F', {0x7f, 0x09, 0x09, 0x09, 0x01}}, {'G', {0x3e, 0x41, 0x49, 0x49, 0x7a}},
    {'H', {0x7f, 0x08, 0x08, 0x08, 0x7f}}, {'I', {0x00, 0x41, 0x7f, 0x41, 0x00}},
    {'K', {0x7f, 0x08, 0x14, 0x22, 0x41}},
    {'L', {0x7f, 0x40, 0x40, 0x40, 0x40}}, {'M', {0x7f, 0x02, 0x0c, 0x02, 0x7f}},
    {'N', {0x7f, 0x04, 0x08, 0x10, 0x7f}}, {'O', {0x3e, 0x41, 0x41, 0x41, 0x3e}},
    {'P', {0x7f, 0x09, 0x09, 0x09, 0x06}},
    {'R', {0x7f, 0x09, 0x19, 0x29, 0x46}}, {'S', {0x46, 0x49, 0x49, 0x49, 0x31}},
    {'T', {0x01, 0x01, 0x7f, 0x01, 0x01}}, {'U', {0x3f, 0x40, 0x40, 0x40, 0x3f}},
    {'V', {0x1f, 0x20, 0x40, 0x20, 0x1f}}, {'Y', {0x07, 0x08, 0x70, 0x08, 0x07}},
    {'0', {0x3e, 0x51, 0x49, 0x45, 0x3e}}, {'1', {0x00, 0x42, 0x7f, 0x40, 0x00}},
    {'2', {0x42, 0x61, 0x51, 0x49, 0x46}}, {'3', {0x21, 0x41, 0x45, 0x4b, 0x31}},
    {'4', {0x18, 0x14, 0x12, 0x7f, 0x10}}, {'5', {0x27, 0x45, 0x45, 0x45, 0x39}},
    {'6', {0x3c, 0x4a, 0x49, 0x49, 0x30}}, {'7', {0x01, 0x71, 0x09, 0x05, 0x03}},
    {'8', {0x36, 0x49, 0x49, 0x49, 0x36}}, {'9', {0x06, 0x49, 0x49, 0x29, 0x1e}},
    {'-', {0x08, 0x08, 0x08, 0x08, 0x08}}, {':', {0x00, 0x36, 0x36, 0x00, 0x00}},
    {'W', {0x3f, 0x40, 0x38, 0x40, 0x3f}},
};

static uint16_t rgb565(uint8_t red, uint8_t green, uint8_t blue)
{
    const uint16_t value = (uint16_t)(((red & 0xf8) << 8) | ((green & 0xfc) << 3) | (blue >> 3));
    return (uint16_t)((value >> 8) | (value << 8));
}

static void lcd_fill(uint16_t color)
{
    for (size_t index = 0; index < LCD_FB_PIXELS; index++) {
        lcd_framebuffer[index] = color;
    }
}

static void lcd_fill_rect(int x, int y, int width, int height, uint16_t color)
{
    const int x_end = x + width > LCD_WIDTH ? LCD_WIDTH : x + width;
    const int y_end = y + height > LCD_HEIGHT ? LCD_HEIGHT : y + height;
    for (int row = y < 0 ? 0 : y; row < y_end; row++) {
        for (int column = x < 0 ? 0 : x; column < x_end; column++) {
            lcd_framebuffer[row * LCD_WIDTH + column] = color;
        }
    }
}

static const glyph_t *find_glyph(char character)
{
    for (size_t index = 0; index < sizeof(glyphs) / sizeof(glyphs[0]); index++) {
        if (glyphs[index].character == character) {
            return &glyphs[index];
        }
    }
    return NULL;
}

static void lcd_draw_text(int x, int y, const char *text, uint16_t color, int scale)
{
    for (; *text; text++) {
        const glyph_t *glyph = find_glyph(*text);
        if (glyph != NULL) {
            for (int column = 0; column < 5; column++) {
                for (int row = 0; row < 7; row++) {
                    if (glyph->columns[column] & (1U << row)) {
                        lcd_fill_rect(x + column * scale, y + row * scale, scale, scale, color);
                    }
                }
            }
        }
        x += 6 * scale;
    }
}

static void lcd_present(void)
{
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(lcd_panel, 0, 0, LCD_WIDTH, LCD_HEIGHT, lcd_framebuffer));
}

static void lcd_render_menu(void)
{
    if (!lcd_ready) {
        return;
    }
    static const char *const menu_items[] = {"FACE", "FINGER", "MANAGER", "OFF"};
    const uint16_t background = rgb565(5, 13, 30);
    const uint16_t header = rgb565(15, 57, 94);
    const uint16_t selected = rgb565(0, 133, 119);
    const uint16_t normal = rgb565(25, 48, 72);
    const uint16_t white = rgb565(235, 245, 255);

    lcd_fill(background);
    lcd_fill_rect(0, 0, LCD_WIDTH, 42, header);
    lcd_draw_text(72, 12, "CDP", white, 3);
    lcd_draw_text(24, 52, "SELECT MODE", white, 2);

    for (int item = 0; item < 4; item++) {
        const int y = 85 + item * 50;
        lcd_fill_rect(15, y, 210, 34, item == selected_menu_item ? selected : normal);
        lcd_draw_text(35, y + 6, menu_items[item], white, 3);
    }

    lcd_present();
}

static void lcd_render_message(const char *title, const char *message)
{
    if (!lcd_ready) {
        return;
    }
    const uint16_t background = rgb565(5, 13, 30);
    const uint16_t header = rgb565(15, 57, 94);
    const uint16_t white = rgb565(235, 245, 255);
    lcd_fill(background);
    lcd_fill_rect(0, 0, LCD_WIDTH, 52, header);
    lcd_draw_text(18, 15, title, white, 3);
    lcd_draw_text(18, 118, message, white, 2);
    lcd_draw_text(30, 240, "ENTER", white, 2);
    lcd_present();
}

static void lcd_render_manager(void)
{
    static const char *const manager_items[] = {
        "HISTORY", "ADD ID", "ADD FACE", "ADD FINGER", "CLEAR IDS", "CLEAR HISTORY",
    };
    lcd_render_message("MANAGER", manager_items[manager_item]);
}

static void lcd_render_history(void)
{
    if (!lcd_ready) {
        return;
    }
    const size_t count = attendance_get_count();
    const uint16_t background = rgb565(5, 13, 30);
    const uint16_t header = rgb565(15, 57, 94);
    const uint16_t white = rgb565(235, 245, 255);
    char title[24] = {0};
    char summary[32] = {0};
    char timestamp[24] = {0};

    lcd_fill(background);
    lcd_fill_rect(0, 0, LCD_WIDTH, 52, header);
    if (count == 0) {
        lcd_draw_text(18, 15, "HISTORY", white, 3);
        lcd_draw_text(18, 118, "NO RECORD", white, 2);
    } else {
        snprintf(title, sizeof(title), "HISTORY %u %u", (unsigned)(history_index + 1), (unsigned)count);
        attendance_format_at(history_index, summary, sizeof(summary), timestamp, sizeof(timestamp));
        lcd_draw_text(12, 15, title, white, 2);
        lcd_draw_text(18, 105, summary, white, 2);
        lcd_draw_text(18, 145, timestamp, white, 1);
    }
    lcd_draw_text(18, 240, "UP DOWN ENTER", white, 2);
    lcd_present();
}

static void lcd_render_preview_overlay(const char *label)
{
    const uint16_t header = rgb565(15, 57, 94);
    const uint16_t white = rgb565(235, 245, 255);
    lcd_fill_rect(0, 0, LCD_WIDTH, 26, header);
    lcd_draw_text(8, 6, label, white, 2);
    lcd_present();
}

static void init_lcd(void)
{
    const spi_bus_config_t bus_config = {
        .sclk_io_num = CDP_LCD_SCLK_GPIO,
        .mosi_io_num = CDP_LCD_MOSI_GPIO,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_FB_PIXELS * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io_handle = NULL;
    const esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = CDP_LCD_DC_GPIO,
        .cs_gpio_num = CDP_LCD_CS_GPIO,
        .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io_handle));

    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = CDP_LCD_RST_GPIO,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io_handle, &panel_config, &lcd_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(lcd_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(lcd_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(lcd_panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(lcd_panel, false));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(lcd_panel, false, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(lcd_panel, true));

    lcd_framebuffer = heap_caps_malloc(LCD_FB_PIXELS * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (lcd_framebuffer == NULL) {
        ESP_LOGE(TAG, "LCD framebuffer allocation failed");
        return;
    }

    lcd_ready = true;
    lcd_render_menu();
    ESP_LOGI(TAG, "ST7789 menu displayed");
}

static void buzzer_beep(uint32_t duration_ms)
{
    gpio_set_level(CDP_BUZZER_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(duration_ms));
    gpio_set_level(CDP_BUZZER_GPIO, 0);
}

static void init_buzzer(void)
{
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << CDP_BUZZER_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&config));
    gpio_set_level(CDP_BUZZER_GPIO, 0);
}

static void init_camera(void)
{
    REG_CLR_BIT(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
    REG_CLR_BIT(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_DP_PULLUP);

    const camera_config_t config = {
        .pin_pwdn = CDP_CAMERA_PWDN_GPIO,
        .pin_reset = CDP_CAMERA_RESET_GPIO,
        .pin_xclk = CDP_CAMERA_XCLK_GPIO,
        .pin_sccb_sda = CDP_CAMERA_SIOD_GPIO,
        .pin_sccb_scl = CDP_CAMERA_SIOC_GPIO,
        .pin_d7 = CDP_CAMERA_D7_GPIO,
        .pin_d6 = CDP_CAMERA_D6_GPIO,
        .pin_d5 = CDP_CAMERA_D5_GPIO,
        .pin_d4 = CDP_CAMERA_D4_GPIO,
        .pin_d3 = CDP_CAMERA_D3_GPIO,
        .pin_d2 = CDP_CAMERA_D2_GPIO,
        .pin_d1 = CDP_CAMERA_D1_GPIO,
        .pin_d0 = CDP_CAMERA_D0_GPIO,
        .pin_vsync = CDP_CAMERA_VSYNC_GPIO,
        .pin_href = CDP_CAMERA_HREF_GPIO,
        .pin_pclk = CDP_CAMERA_PCLK_GPIO,
        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_JPEG,
        .frame_size = FRAMESIZE_QVGA,
        .jpeg_quality = 10,
        .fb_count = 2,
        .grab_mode = CAMERA_GRAB_LATEST,
        .fb_location = CAMERA_FB_IN_PSRAM,
    };

    const esp_err_t result = esp_camera_init(&config);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "OV2640 initialization failed: %s", esp_err_to_name(result));
        return;
    }

    camera_fb_t *frame = esp_camera_fb_get();
    if (frame == NULL) {
        ESP_LOGE(TAG, "OV2640 started but test capture failed");
        esp_camera_deinit();
        return;
    }

    ESP_LOGI(TAG, "OV2640 capture OK: %dx%d, %u bytes, JPEG", frame->width, frame->height,
             (unsigned)frame->len);
    esp_camera_fb_return(frame);
    camera_online = true;
}

static esp_err_t init_face_storage(void)
{
    const esp_vfs_spiffs_conf_t config = {
        .base_path = "/spiffs",
        .partition_label = "faces",
        .max_files = 4,
        .format_if_mount_failed = true,
    };
    return esp_vfs_spiffs_register(&config);
}

static void report_face_result(const char *action, face_engine_result_t result)
{
    switch (result.state) {
    case FACE_ENGINE_MATCH:
        ESP_LOGI(TAG, "%s: MATCH ID=%d similarity=%d.%d%% faces=%d", action, result.id,
                 result.similarity_milli / 10, result.similarity_milli % 10, result.face_count);
        buzzer_beep(70);
        vTaskDelay(pdMS_TO_TICKS(70));
        buzzer_beep(70);
        break;
    case FACE_ENGINE_ENROLLED:
        ESP_LOGI(TAG, "%s: ENROLLED ID=%d", action, result.id);
        buzzer_beep(180);
        break;
    case FACE_ENGINE_UNKNOWN:
        ESP_LOGI(TAG, "%s: FACE FOUND but UNKNOWN (faces=%d)", action, result.face_count);
        buzzer_beep(45);
        break;
    case FACE_ENGINE_NO_FACE:
        ESP_LOGI(TAG, "%s: NO FACE", action);
        break;
    default:
        ESP_LOGE(TAG, "%s: camera/model error", action);
        break;
    }
}

static esp_err_t init_i2c(void)
{
    const i2c_master_bus_config_t bus_config = {
        .i2c_port = CDP_I2C_PORT,
        .sda_io_num = CDP_I2C_SDA_GPIO,
        .scl_io_num = CDP_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_config, &pcf_i2c_bus), TAG, "I2C bus creation failed");

    const i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CDP_PCF8574_ADDR,
        .scl_speed_hz = 100000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(pcf_i2c_bus, &device_config, &pcf8574_device), TAG,
                        "PCF8574 device creation failed");

    const uint8_t all_inputs = 0xff;
    return i2c_master_transmit(pcf8574_device, &all_inputs, sizeof(all_inputs), pdMS_TO_TICKS(100));
}

static esp_err_t read_pcf8574(uint8_t *state)
{
    return i2c_master_receive(pcf8574_device, state, sizeof(*state), pdMS_TO_TICKS(100));
}

static void init_fingerprint_uart(void)
{
    const uart_config_t config = {
        .baud_rate = CDP_FP_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_param_config(CDP_FINGERPRINT_UART, &config));
    ESP_ERROR_CHECK(uart_set_pin(CDP_FINGERPRINT_UART, CDP_FP_TX_GPIO, CDP_FP_RX_GPIO,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(CDP_FINGERPRINT_UART, 1024, 0, 0, NULL, 0));
}

static esp_err_t as608_read_exact(uint8_t *buffer, size_t length, TickType_t timeout)
{
    const TickType_t deadline = xTaskGetTickCount() + timeout;
    size_t received = 0;

    while (received < length && xTaskGetTickCount() < deadline) {
        const int count = uart_read_bytes(CDP_FINGERPRINT_UART, buffer + received,
                                          length - received, pdMS_TO_TICKS(20));
        if (count > 0) {
            received += count;
        }
    }
    return received == length ? ESP_OK : ESP_ERR_TIMEOUT;
}

static esp_err_t as608_receive_confirmation(uint8_t *confirmation, uint8_t *response_data,
                                             size_t *response_data_length)
{
    uint8_t previous = 0;
    bool header_found = false;
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(700);

    while (xTaskGetTickCount() < deadline) {
        uint8_t current = 0;
        if (as608_read_exact(&current, 1, pdMS_TO_TICKS(30)) != ESP_OK) {
            continue;
        }
        if (previous == 0xef && current == 0x01) {
            header_found = true;
            break;
        }
        previous = current;
    }
    if (!header_found) {
        return ESP_ERR_TIMEOUT;
    }

    uint8_t prefix[7];
    ESP_RETURN_ON_ERROR(as608_read_exact(prefix, sizeof(prefix), pdMS_TO_TICKS(120)), TAG, "AS608 response prefix timeout");
    const uint16_t packet_length = ((uint16_t)prefix[5] << 8) | prefix[6];
    if (prefix[4] != 0x07 || packet_length < 3 || packet_length > 32) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t payload[32];
    ESP_RETURN_ON_ERROR(as608_read_exact(payload, packet_length, pdMS_TO_TICKS(180)), TAG, "AS608 response payload timeout");
    *confirmation = payload[0];
    const size_t data_length = packet_length - 3;
    if (response_data_length != NULL) {
        const size_t capacity = *response_data_length;
        *response_data_length = data_length;
        if (response_data != NULL && capacity >= data_length) {
            memcpy(response_data, payload + 1, data_length);
        } else if (data_length > 0 && response_data != NULL) {
            return ESP_ERR_INVALID_SIZE;
        }
    }
    return ESP_OK;
}

static esp_err_t as608_send_command_response(const uint8_t *packet, size_t packet_length, uint8_t *confirmation,
                                             uint8_t *response_data, size_t *response_data_length)
{
    uart_flush_input(CDP_FINGERPRINT_UART);
    if (uart_write_bytes(CDP_FINGERPRINT_UART, packet, packet_length) != packet_length) {
        return ESP_FAIL;
    }
    ESP_RETURN_ON_ERROR(uart_wait_tx_done(CDP_FINGERPRINT_UART, pdMS_TO_TICKS(100)), TAG, "AS608 TX timeout");
    return as608_receive_confirmation(confirmation, response_data, response_data_length);
}

static esp_err_t as608_send_command(const uint8_t *packet, size_t packet_length, uint8_t *confirmation)
{
    return as608_send_command_response(packet, packet_length, confirmation, NULL, NULL);
}

static esp_err_t as608_verify_password(void)
{
    static const uint8_t verify_password[] = {
        0xef, 0x01, 0xff, 0xff, 0xff, 0xff, 0x01, 0x00, 0x07, 0x13,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x1b,
    };
    uint8_t confirmation = 0xff;
    const esp_err_t result = as608_send_command(verify_password, sizeof(verify_password), &confirmation);
    if (result != ESP_OK) {
        return result;
    }
    return confirmation == 0x00 ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static bool as608_probe(void)
{
    static const uint32_t baud_rates[] = {57600, 9600, 19200, 38400, 115200};
    for (size_t index = 0; index < sizeof(baud_rates) / sizeof(baud_rates[0]); index++) {
        ESP_ERROR_CHECK(uart_set_baudrate(CDP_FINGERPRINT_UART, baud_rates[index]));
        vTaskDelay(pdMS_TO_TICKS(30));
        if (as608_verify_password() == ESP_OK) {
            as608_baud_rate = baud_rates[index];
            return true;
        }
    }
    ESP_ERROR_CHECK(uart_set_baudrate(CDP_FINGERPRINT_UART, CDP_FP_BAUD_RATE));
    return false;
}

static esp_err_t as608_capture_image(uint8_t *confirmation)
{
    static const uint8_t get_image[] = {
        0xef, 0x01, 0xff, 0xff, 0xff, 0xff, 0x01, 0x00, 0x03, 0x01, 0x00, 0x05,
    };
    return as608_send_command(get_image, sizeof(get_image), confirmation);
}

static esp_err_t as608_img2tz(uint8_t buffer_id, uint8_t *confirmation)
{
    const uint8_t packet[] = {0xef,0x01,0xff,0xff,0xff,0xff,0x01,0x00,0x04,0x02,buffer_id,0x00,(uint8_t)(0x07 + buffer_id)};
    return as608_send_command(packet, sizeof(packet), confirmation);
}

static esp_err_t as608_reg_model(uint8_t *confirmation)
{
    static const uint8_t packet[] = {0xef,0x01,0xff,0xff,0xff,0xff,0x01,0x00,0x03,0x05,0x00,0x09};
    return as608_send_command(packet, sizeof(packet), confirmation);
}

static esp_err_t as608_store_template(uint16_t id, uint8_t *confirmation)
{
    const uint16_t checksum = (uint16_t)(0x0e + (id >> 8) + (id & 0xff));
    const uint8_t packet[] = {0xef,0x01,0xff,0xff,0xff,0xff,0x01,0x00,0x06,0x06,0x01,(uint8_t)(id >> 8),(uint8_t)id,(uint8_t)(checksum >> 8),(uint8_t)checksum};
    return as608_send_command(packet, sizeof(packet), confirmation);
}

static esp_err_t as608_get_template_count(uint16_t *count)
{
    static const uint8_t packet[] = {0xef,0x01,0xff,0xff,0xff,0xff,0x01,0x00,0x03,0x1d,0x00,0x21};
    uint8_t confirmation = 0xff;
    uint8_t response[2] = {0};
    size_t response_length = sizeof(response);
    ESP_RETURN_ON_ERROR(as608_send_command_response(packet, sizeof(packet), &confirmation,
                                                     response, &response_length), TAG, "AS608 count failed");
    if (confirmation != 0x00 || response_length < 2) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *count = ((uint16_t)response[0] << 8) | response[1];
    return ESP_OK;
}

static esp_err_t as608_delete_template(uint16_t id)
{
    const uint16_t checksum = (uint16_t)(0x15 + (id >> 8) + (id & 0xff));
    const uint8_t packet[] = {0xef,0x01,0xff,0xff,0xff,0xff,0x01,0x00,0x07,0x0c,(uint8_t)(id >> 8),(uint8_t)id,0x00,0x01,(uint8_t)(checksum >> 8),(uint8_t)checksum};
    uint8_t confirmation = 0xff;
    ESP_RETURN_ON_ERROR(as608_send_command(packet, sizeof(packet), &confirmation), TAG,
                        "AS608 delete command failed");
    return confirmation == 0x00 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t as608_empty_library(void)
{
    static const uint8_t packet[] = {0xef,0x01,0xff,0xff,0xff,0xff,0x01,0x00,0x03,0x0d,0x00,0x11};
    uint8_t confirmation = 0xff;
    ESP_RETURN_ON_ERROR(as608_send_command(packet, sizeof(packet), &confirmation), TAG,
                        "AS608 empty library command failed");
    return confirmation == 0x00 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t as608_search_template(uint16_t *matched_id, uint8_t *confirmation)
{
    static const uint8_t packet[] = {0xef,0x01,0xff,0xff,0xff,0xff,0x01,0x00,0x08,0x04,0x01,0x00,0x00,0x00,0xa3,0x00,0xb1};
    uint8_t response[4] = {0};
    size_t response_length = sizeof(response);
    ESP_RETURN_ON_ERROR(as608_send_command_response(packet, sizeof(packet), confirmation,
                                                     response, &response_length), TAG, "AS608 search failed");
    if (*confirmation == 0x00 && response_length >= 4) {
        *matched_id = ((uint16_t)response[0] << 8) | response[1];
        ESP_LOGI(TAG, "AS608 search match: ID=%u score=%u", *matched_id,
                 ((uint16_t)response[2] << 8) | response[3]);
    }
    return ESP_OK;
}

static void init_touch_input(void)
{
    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << CDP_FP_TOUCH_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&config));
}

static void enter_finger_ready(void)
{
    ui_state = UI_FINGER_READY;
    finger_arm_after = xTaskGetTickCount() + pdMS_TO_TICKS(400);
    finger_wait_release = gpio_get_level(CDP_FP_TOUCH_GPIO) != 0;
    lcd_render_message("FINGER", "PLACE FINGER");
}

static void begin_finger_enrollment(ui_state_t state, uint16_t id, const char *title)
{
    char prompt[24] = {0};
    ui_state = state;
    finger_enroll_id = id;
    finger_enroll_stage = 0;
    finger_arm_after = xTaskGetTickCount() + pdMS_TO_TICKS(700);
    finger_wait_release = gpio_get_level(CDP_FP_TOUCH_GPIO) != 0;
    snprintf(prompt, sizeof(prompt), "ID %u PLACE", id);
    lcd_render_message(title, prompt);
}

static void rollback_combined_enroll(void)
{
    const int result = face_engine_delete_last();
    ESP_LOGW(TAG, "ADD ID cancelled; face rollback %s", result == 0 ? "OK" : "FAILED");
}

static void ui_enter(void)
{
    if (ui_state == UI_HISTORY) {
        ui_state = UI_MANAGER;
        lcd_render_manager();
        return;
    }

    if (ui_state == UI_CLEAR_IDS) {
        const bool face_cleared = face_engine_clear_all() == 0;
        const bool finger_cleared = as608_online && as608_empty_library() == ESP_OK;
        ESP_LOGI(TAG, "Clear all identities: face=%s finger=%s", face_cleared ? "cleared" : "error",
                 finger_cleared ? "cleared" : "error");
        ui_state = UI_MANAGER;
        lcd_render_message("CLEAR IDS", (face_cleared && finger_cleared) ? "CLEAR DONE" : "TRY AGAIN");
        return;
    }

    if (ui_state == UI_CLEAR_HISTORY) {
        const esp_err_t clear_result = attendance_clear();
        ui_state = UI_MANAGER;
        lcd_render_message("CLEAR HISTORY", clear_result == ESP_OK ? "CLEAR DONE" : "TRY AGAIN");
        return;
    }

    if (ui_state == UI_HOME) {
        switch (selected_menu_item) {
        case 0:
            ui_state = UI_FACE_READY;
            last_face_check_attempt = 0;
            last_preview_time = 0;
            lcd_render_message("FACE", "LOOK AT FACE");
            return;
        case 1:
            enter_finger_ready();
            return;
        case 2:
            ui_state = UI_MANAGER;
            manager_item = 0;
            lcd_render_manager();
            return;
        default:
            ui_state = UI_OFF;
            if (lcd_ready) {
                esp_lcd_panel_disp_on_off(lcd_panel, false);
            }
            ESP_LOGI(TAG, "Display off, waiting for PIR or button");
            return;
        }
    }

    if (ui_state == UI_MANAGER) {
        if (manager_item == 0) {
            attendance_print_recent(5);
            const size_t count = attendance_get_count();
            history_index = count == 0 ? 0 : count - 1;
            ui_state = UI_HISTORY;
            lcd_render_history();
        } else if (manager_item == 1) {
            uint16_t finger_count = 0;
            const int face_count = face_engine_get_enrolled_count();
            if (!face_engine_ready || !as608_online || face_count < 0 ||
                as608_get_template_count(&finger_count) != ESP_OK || finger_count >= 162) {
                lcd_render_message("ADD ID", "SENSOR ERROR");
                return;
            }
            if (face_count != (int)finger_count) {
                lcd_render_message("ADD ID", "SYNC IDS FIRST");
                return;
            }
            combined_enroll_id = (uint16_t)face_count + 1;
            ui_state = UI_ID_FACE_ENROLL;
            last_face_enroll_attempt = 0;
            last_preview_time = 0;
            lcd_render_message("ADD ID", "LOOK AT FACE");
        } else if (manager_item == 2) {
            ui_state = UI_FACE_ENROLL;
            last_face_enroll_attempt = 0;
            last_preview_time = 0;
            lcd_render_message("ADD FACE", "LOOK AT FACE");
        } else if (manager_item == 3) {
            uint16_t stored_count = 0;
            if (!as608_online || as608_get_template_count(&stored_count) != ESP_OK || stored_count >= 162) {
                ui_state = UI_MANAGER;
                lcd_render_message("ADD FINGER", "SENSOR ERROR");
                return;
            }
            begin_finger_enrollment(UI_FINGER_ENROLL, stored_count + 1, "ADD FINGER");
        } else if (manager_item == 4) {
            ui_state = UI_CLEAR_IDS;
            lcd_render_message("CLEAR IDS", "ENTER CONFIRM");
        } else {
            ui_state = UI_CLEAR_HISTORY;
            lcd_render_message("CLEAR HISTORY", "ENTER CONFIRM");
        }
        return;
    }

    if (ui_state == UI_ID_FINGER_PAUSE || ui_state == UI_ID_FINGER_ENROLL) {
        rollback_combined_enroll();
    }
    ui_state = UI_HOME;
    lcd_render_menu();
}

static void wake_from_off(void)
{
    if (lcd_ready) {
        esp_lcd_panel_disp_on_off(lcd_panel, true);
    }
    ui_state = UI_HOME;
    lcd_render_menu();
    ESP_LOGI(TAG, "Woke up from OFF state");
}

static void handle_pcf_state(uint8_t state)
{
    const bool up_pressed = !(state & (1U << CDP_PCF_BTN_UP_BIT));
    const bool down_pressed = !(state & (1U << CDP_PCF_BTN_DOWN_BIT));
    const bool enter_pressed = !(state & (1U << CDP_PCF_BTN_ENTER_BIT));
    const bool motion_detected = state & (1U << CDP_PCF_PIR_BIT);
    const bool was_motion_detected = last_pcf_state & (1U << CDP_PCF_PIR_BIT);
    const bool motion_rising = motion_detected && !was_motion_detected;

    ESP_LOGI(TAG, "PCF=0x%02x | UP=%d DOWN=%d ENTER=%d PIR=%d", state,
             up_pressed, down_pressed, enter_pressed, motion_detected);

    const uint8_t previous_state = last_pcf_state;
    const bool up_just_pressed = (previous_state & (1U << CDP_PCF_BTN_UP_BIT)) && up_pressed;
    const bool down_just_pressed = (previous_state & (1U << CDP_PCF_BTN_DOWN_BIT)) && down_pressed;
    const bool enter_just_pressed = (previous_state & (1U << CDP_PCF_BTN_ENTER_BIT)) && enter_pressed;
    const bool button_debounced = (xTaskGetTickCount() - last_button_action) >= pdMS_TO_TICKS(180);

    if (ui_state == UI_OFF) {
        if (up_just_pressed || down_just_pressed || enter_just_pressed || motion_rising) {
            last_button_action = xTaskGetTickCount();
            wake_from_off();
        }
        return;
    }

    if (up_just_pressed && button_debounced) {
        last_button_action = xTaskGetTickCount();
        buzzer_beep(20);
        if (ui_state == UI_HISTORY) {
            if (history_index > 0) {
                history_index--;
            }
            lcd_render_history();
        } else if (ui_state == UI_CLEAR_IDS || ui_state == UI_CLEAR_HISTORY) {
            ui_state = UI_MANAGER;
            lcd_render_manager();
        } else if (ui_state == UI_MANAGER) {
            manager_item = (manager_item + 5) % 6;
            lcd_render_manager();
        } else if (ui_state != UI_HOME) {
            if (ui_state == UI_ID_FINGER_PAUSE || ui_state == UI_ID_FINGER_ENROLL) {
                rollback_combined_enroll();
            }
            ui_state = UI_HOME;
            lcd_render_menu();
        } else {
            selected_menu_item = (selected_menu_item + 3) % 4;
            lcd_render_menu();
        }
    }

    if (down_just_pressed && button_debounced) {
        last_button_action = xTaskGetTickCount();
        buzzer_beep(20);
        if (ui_state == UI_HISTORY) {
            const size_t count = attendance_get_count();
            if (history_index + 1 < count) {
                history_index++;
            }
            lcd_render_history();
        } else if (ui_state == UI_CLEAR_IDS || ui_state == UI_CLEAR_HISTORY) {
            ui_state = UI_MANAGER;
            lcd_render_manager();
        } else if (ui_state == UI_MANAGER) {
            manager_item = (manager_item + 1) % 6;
            lcd_render_manager();
        } else if (ui_state != UI_HOME) {
            if (ui_state == UI_ID_FINGER_PAUSE || ui_state == UI_ID_FINGER_ENROLL) {
                rollback_combined_enroll();
            }
            ui_state = UI_HOME;
            lcd_render_menu();
        } else {
            selected_menu_item = (selected_menu_item + 1) % 4;
            lcd_render_menu();
        }
    }

    if (enter_just_pressed && button_debounced) {
        last_button_action = xTaskGetTickCount();
        buzzer_beep(25);
        ui_enter();
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "CDP firmware starting");
    ESP_LOGI(TAG, "Reset reason: %d (identity data always preserved)", esp_reset_reason());

    esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result == ESP_ERR_NVS_NO_FREE_PAGES || nvs_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_result);

    manual_clock_init();
    char clock_text[24] = {0};
    manual_clock_format(clock_text, sizeof(clock_text));
    ESP_LOGI(TAG, "Boot clock: %s ICT", clock_text);

    init_buzzer();
    led_status_init();
    buzzer_beep(60);
    vTaskDelay(pdMS_TO_TICKS(80));
    buzzer_beep(60);

    const esp_err_t i2c_result = init_i2c();
    if (i2c_result == ESP_OK) {
        ESP_LOGI(TAG, "PCF8574A detected at I2C address 0x%02x", CDP_PCF8574_ADDR);
    } else {
        ESP_LOGW(TAG, "PCF8574A unavailable (%s)", esp_err_to_name(i2c_result));
    }

    init_fingerprint_uart();
    init_touch_input();
    init_lcd();
    init_camera();

    const esp_err_t storage_result = init_face_storage();
    if (storage_result == ESP_OK) {
        ESP_ERROR_CHECK(attendance_init());
        face_engine_ready = camera_online && face_engine_init("/spiffs/face.db") == 0;
        ESP_LOGI(TAG, "Face engine: %s", face_engine_ready ? "READY" : "unavailable");
    } else {
        ESP_LOGE(TAG, "Face storage unavailable: %s", esp_err_to_name(storage_result));
    }

    wifi_time_start();

    ESP_LOGI(TAG, "AS608 UART configured: TX=%d RX=%d baud=%d", CDP_FP_TX_GPIO,
             CDP_FP_RX_GPIO, CDP_FP_BAUD_RATE);
    vTaskDelay(pdMS_TO_TICKS(200));
    as608_online = as608_probe();
    ESP_LOGI(TAG, "AS608 handshake: %s (baud=%" PRIu32 ")", as608_online ? "OK" : "FAILED", as608_baud_rate);

    TickType_t last_heartbeat = xTaskGetTickCount();
    while (true) {
        if (i2c_result == ESP_OK) {
            uint8_t pcf_state = 0xff;
            if (read_pcf8574(&pcf_state) == ESP_OK && pcf_state != last_pcf_state) {
                handle_pcf_state(pcf_state);
                last_pcf_state = pcf_state;
            }
        }

        const int touch_state = gpio_get_level(CDP_FP_TOUCH_GPIO);
        if (touch_state != last_touch_state) {
            last_touch_state = touch_state;
            ESP_LOGI(TAG, "AS608 TCH=%d", touch_state);
            if (!touch_state && (ui_state == UI_FINGER_ENROLL || ui_state == UI_ID_FINGER_ENROLL ||
                                 ui_state == UI_FINGER_READY)) {
                finger_wait_release = false;
            }
            if (touch_state && as608_online && !finger_wait_release &&
                xTaskGetTickCount() >= finger_arm_after &&
                (ui_state == UI_FINGER_ENROLL || ui_state == UI_ID_FINGER_ENROLL)) {
                const char *title = ui_state == UI_ID_FINGER_ENROLL ? "ADD ID" : "ADD FINGER";
                uint8_t confirmation = 0xff;
                const esp_err_t capture_result = as608_capture_image(&confirmation);
                if (capture_result == ESP_OK && confirmation == 0x00 &&
                    as608_img2tz(finger_enroll_stage == 0 ? 1 : 2, &confirmation) == ESP_OK && confirmation == 0x00) {
                    if (finger_enroll_stage == 0) {
                        finger_enroll_stage = 1;
                        finger_wait_release = true;
                        lcd_render_message(title, "REMOVE FINGER");
                    } else if (as608_reg_model(&confirmation) == ESP_OK && confirmation == 0x00 &&
                               as608_store_template(finger_enroll_id, &confirmation) == ESP_OK && confirmation == 0x00) {
                        char result_text[24] = {0};
                        const bool combined = ui_state == UI_ID_FINGER_ENROLL;
                        snprintf(result_text, sizeof(result_text), combined ? "ID %u DONE" : "FINGER ID %u",
                                 finger_enroll_id);
                        lcd_render_message(title, result_text);
                        ESP_LOGI(TAG, "AS608 enrolled template ID=%u", finger_enroll_id);
                        led_status_flash(0, 160, 0, 1500);
                        buzzer_beep(180);
                        ui_state = UI_HOME;
                        finger_enroll_stage = 0;
                        transient_message_until = xTaskGetTickCount() + pdMS_TO_TICKS(1500);
                    } else {
                        finger_wait_release = true;
                        led_status_flash(160, 0, 0, 1200);
                        lcd_render_message(title, "TRY AGAIN");
                    }
                } else {
                    finger_wait_release = true;
                    led_status_flash(160, 0, 0, 1200);
                    lcd_render_message(title, "TRY AGAIN");
                }
            } else if (!touch_state && (ui_state == UI_FINGER_ENROLL || ui_state == UI_ID_FINGER_ENROLL) &&
                       finger_enroll_stage == 1) {
                finger_enroll_stage = 2;
                finger_arm_after = xTaskGetTickCount() + pdMS_TO_TICKS(700);
                lcd_render_message(ui_state == UI_ID_FINGER_ENROLL ? "ADD ID" : "ADD FINGER", "PLACE FINGER");
            } else if (touch_state && as608_online &&
                       !finger_wait_release && xTaskGetTickCount() >= finger_arm_after &&
                       ui_state == UI_FINGER_READY) {
                uint8_t confirmation = 0xff;
                uint16_t matched_id = 0;
                attendance_result_t saved = ATTENDANCE_ERROR;
                const esp_err_t capture_result = as608_capture_image(&confirmation);
                const bool match = capture_result == ESP_OK && confirmation == 0x00 &&
                                   as608_img2tz(1, &confirmation) == ESP_OK && confirmation == 0x00 &&
                                   as608_search_template(&matched_id, &confirmation) == ESP_OK && confirmation == 0x00;
                ESP_LOGI(TAG, "AS608 search: %s", match ? "MATCH" : "UNKNOWN");
                if (match) {
                    saved = attendance_record(matched_id, "FINGER");
                    ESP_LOGI(TAG, "Finger attendance: %s", saved == ATTENDANCE_RECORDED ? "SAVED" :
                             saved == ATTENDANCE_DUPLICATE ? "DUPLICATE" :
                             saved == ATTENDANCE_TIME_UNAVAILABLE ? "CLOCK WAIT" : "ERROR");
                }
                lcd_render_message("FINGER", match ? attendance_ui_message(saved) : "UNKNOWN");
                if (match && saved == ATTENDANCE_RECORDED) {
                    led_status_flash(0, 160, 0, 1500);
                } else if (match && saved == ATTENDANCE_DUPLICATE) {
                    led_status_flash(160, 90, 0, 1500);
                } else {
                    led_status_flash(160, 0, 0, 1200);
                }
                if (match) {
                    buzzer_beep(70);
                    vTaskDelay(pdMS_TO_TICKS(70));
                    buzzer_beep(70);
                } else {
                    buzzer_beep(70);
                }
                ui_state = UI_HOME;
                transient_message_until = xTaskGetTickCount() + pdMS_TO_TICKS(1500);
            }
        }

        const TickType_t now = xTaskGetTickCount();

        if (!wifi_clock_sync_processed && wifi_time_is_synced()) {
            wifi_clock_sync_processed = true;
            wifi_time_stop();
            ESP_LOGI(TAG, "Wi-Fi clock synchronized; radio stopped");
            if (ui_state == UI_HOME) {
                lcd_render_message("WIFI CLOCK", "TIME SYNCED");
                transient_message_until = now + pdMS_TO_TICKS(1200);
            }
        }

        if (lcd_ready && face_engine_ready &&
            (ui_state == UI_FACE_READY || ui_state == UI_FACE_ENROLL || ui_state == UI_ID_FACE_ENROLL) &&
            (now - last_preview_time) >= pdMS_TO_TICKS(150)) {
            last_preview_time = now;
            if (face_engine_capture_preview(lcd_framebuffer, LCD_WIDTH, LCD_HEIGHT)) {
                lcd_render_preview_overlay(ui_state == UI_FACE_READY ? "FACE" :
                                           ui_state == UI_FACE_ENROLL ? "ADD FACE" : "ADD ID");
            }
        }

        if (ui_state == UI_FACE_READY && face_engine_ready &&
            (now - last_face_check_attempt) >= pdMS_TO_TICKS(800)) {
            last_face_check_attempt = now;
            const face_engine_result_t result = face_engine_recognize();
            if (result.state == FACE_ENGINE_MATCH) {
                report_face_result("AUTO FACE CHECK", result);
                const attendance_result_t saved = attendance_record((uint16_t)result.id, "FACE");
                ESP_LOGI(TAG, "Auto face attendance: %s", saved == ATTENDANCE_RECORDED ? "SAVED" :
                         saved == ATTENDANCE_DUPLICATE ? "DUPLICATE" :
                         saved == ATTENDANCE_TIME_UNAVAILABLE ? "CLOCK WAIT" : "ERROR");
                lcd_render_message("FACE", attendance_ui_message(saved));
                if (saved == ATTENDANCE_RECORDED) {
                    led_status_flash(0, 160, 0, 1500);
                } else if (saved == ATTENDANCE_DUPLICATE) {
                    led_status_flash(160, 90, 0, 1500);
                } else {
                    led_status_flash(160, 0, 0, 1200);
                }
                ui_state = UI_HOME;
                transient_message_until = now + pdMS_TO_TICKS(1500);
            } else if (result.state == FACE_ENGINE_UNKNOWN) {
                ESP_LOGI(TAG, "AUTO FACE CHECK: FACE FOUND but UNKNOWN");
            }
        }

        if ((ui_state == UI_FACE_ENROLL || ui_state == UI_ID_FACE_ENROLL) && face_engine_ready &&
            (now - last_face_enroll_attempt) >= pdMS_TO_TICKS(2000)) {
            last_face_enroll_attempt = now;
            const bool combined = ui_state == UI_ID_FACE_ENROLL;
            const face_engine_result_t result = face_engine_enroll();
            report_face_result(combined ? "ADD ID FACE" : "FACE ENROLL", result);
            if (result.state == FACE_ENGINE_ENROLLED) {
                char result_text[24] = {0};
                if (combined) {
                    if (result.id != combined_enroll_id) {
                        ESP_LOGE(TAG, "ADD ID stopped: face ID=%d expected=%u", result.id, combined_enroll_id);
                        face_engine_delete_last();
                        led_status_flash(160, 0, 0, 1200);
                        ui_state = UI_MANAGER;
                        lcd_render_message("ADD ID", "TRY AGAIN");
                    } else {
                        ESP_LOGI(TAG, "ADD ID face complete: ID=%d; pausing before fingerprint", result.id);
                        ui_state = UI_ID_FINGER_PAUSE;
                        combined_finger_start_after = now + pdMS_TO_TICKS(2000);
                        lcd_render_message("ADD ID", "GET FINGER READY");
                    }
                } else {
                    snprintf(result_text, sizeof(result_text), "FACE ID %d", result.id);
                    ui_state = UI_HOME;
                    led_status_flash(0, 160, 0, 1500);
                    lcd_render_message("ADD FACE", result_text);
                    transient_message_until = now + pdMS_TO_TICKS(1500);
                }
            }
        }

        if (ui_state == UI_ID_FINGER_PAUSE && now >= combined_finger_start_after) {
            ESP_LOGI(TAG, "ADD ID fingerprint phase starting: ID=%u", combined_enroll_id);
            begin_finger_enrollment(UI_ID_FINGER_ENROLL, combined_enroll_id, "ADD ID");
        }

        if ((now - last_heartbeat) >= pdMS_TO_TICKS(5000)) {
            last_heartbeat = now;
            char time_text[24] = {0};
            manual_clock_format(time_text, sizeof(time_text));
            ESP_LOGI(TAG, "Alive | camera=%s face=%s wifi_state=%d time=%s%s",
                     camera_online ? "OK" : "unavailable", face_engine_ready ? "READY" : "unavailable",
                     (int)wifi_time_get_state(), time_text,
                     manual_clock_is_synced() ? " (NTP)" : " (local)");
        }

        if (ui_state == UI_HOME && transient_message_until != 0 && now >= transient_message_until) {
            transient_message_until = 0;
            lcd_render_menu();
        }

        const bool led_scanning = ui_state == UI_FACE_READY || ui_state == UI_FINGER_READY ||
                                  ui_state == UI_FACE_ENROLL || ui_state == UI_FINGER_ENROLL ||
                                  ui_state == UI_ID_FACE_ENROLL || ui_state == UI_ID_FINGER_PAUSE ||
                                  ui_state == UI_ID_FINGER_ENROLL;
        led_status_update(led_scanning, ui_state == UI_OFF);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
