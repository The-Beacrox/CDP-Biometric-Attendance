#pragma once

#include <stdbool.h>
#include <stdint.h>

void led_status_init(void);
void led_status_flash(uint8_t red, uint8_t green, uint8_t blue, uint32_t duration_ms);
void led_status_update(bool scanning, bool sleeping);
