#pragma once

#define CDP_I2C_PORT             I2C_NUM_0
#define CDP_I2C_SDA_GPIO         41
#define CDP_I2C_SCL_GPIO         40
#define CDP_PCF8574_ADDR         0x38

#define CDP_PCF_BTN_UP_BIT       0
#define CDP_PCF_BTN_DOWN_BIT     1
#define CDP_PCF_BTN_ENTER_BIT    2
#define CDP_PCF_PIR_BIT          3

#define CDP_PCF_INT_GPIO         39

#define CDP_FINGERPRINT_UART     UART_NUM_1
#define CDP_FP_TX_GPIO           11
#define CDP_FP_RX_GPIO           10
#define CDP_FP_TOUCH_GPIO        12
#define CDP_FP_BAUD_RATE         57600

#define CDP_WS2812_GPIO          13
#define CDP_BUZZER_GPIO          14

#define CDP_LCD_CS_GPIO          21
#define CDP_LCD_DC_GPIO          47
#define CDP_LCD_RST_GPIO         38
#define CDP_LCD_MOSI_GPIO        2
#define CDP_LCD_SCLK_GPIO        1

#define CDP_CAMERA_SIOD_GPIO     4
#define CDP_CAMERA_SIOC_GPIO     5
#define CDP_CAMERA_VSYNC_GPIO    6
#define CDP_CAMERA_HREF_GPIO     7
#define CDP_CAMERA_PCLK_GPIO     8
#define CDP_CAMERA_D0_GPIO       20
#define CDP_CAMERA_D1_GPIO       46
#define CDP_CAMERA_D2_GPIO       9
#define CDP_CAMERA_D3_GPIO       3
#define CDP_CAMERA_D4_GPIO       19
#define CDP_CAMERA_D5_GPIO       18
#define CDP_CAMERA_D6_GPIO       17
#define CDP_CAMERA_D7_GPIO       15
#define CDP_CAMERA_XCLK_GPIO     16
#define CDP_CAMERA_PWDN_GPIO     42
#define CDP_CAMERA_RESET_GPIO    48
