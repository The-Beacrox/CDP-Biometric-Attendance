idf_component_register(SRCS "app_main.c" "face_engine.cpp" "manual_clock.c" "wifi_time.c" "attendance.c" "led_status.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_spi esp_driver_uart
                                esp_lcd esp32-camera human_face_detect human_face_recognition spiffs
                                esp_wifi esp_netif esp_event nvs_flash lwip esp_timer led_strip)
