#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    ATTENDANCE_RECORDED,
    ATTENDANCE_DUPLICATE,
    ATTENDANCE_TIME_UNAVAILABLE,
    ATTENDANCE_ERROR,
} attendance_result_t;

esp_err_t attendance_init(void);
attendance_result_t attendance_record(uint16_t person_id, const char *method);
esp_err_t attendance_clear(void);
size_t attendance_get_count(void);
bool attendance_format_at(size_t index, char *summary, size_t summary_size,
                          char *timestamp, size_t timestamp_size);
void attendance_print_recent(size_t max_records);
