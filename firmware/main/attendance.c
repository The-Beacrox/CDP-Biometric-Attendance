#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"

#include "attendance.h"
#include "manual_clock.h"

#define ATTENDANCE_FILE "/spiffs/attendance.csv"
#define ATTENDANCE_COOLDOWN_SECONDS 60

static const char *TAG = "attendance";
static uint16_t s_last_person_id;
static time_t s_last_record_time;
static bool s_has_last_record;

esp_err_t attendance_init(void)
{
    FILE *file = fopen(ATTENDANCE_FILE, "a");
    if (file == NULL) {
        ESP_LOGE(TAG, "Cannot create %s", ATTENDANCE_FILE);
        return ESP_FAIL;
    }
    fclose(file);
    ESP_LOGI(TAG, "Attendance storage ready: %s", ATTENDANCE_FILE);
    return ESP_OK;
}

attendance_result_t attendance_record(uint16_t person_id, const char *method)
{
    const time_t now = manual_clock_now();
    if (!manual_clock_is_valid()) {
        ESP_LOGW(TAG, "Attendance ignored: system clock not set");
        return ATTENDANCE_TIME_UNAVAILABLE;
    }
    if (s_has_last_record && person_id == s_last_person_id &&
        difftime(now, s_last_record_time) < ATTENDANCE_COOLDOWN_SECONDS) {
        ESP_LOGI(TAG, "Duplicate ignored: ID=%u (%s)", person_id, method);
        return ATTENDANCE_DUPLICATE;
    }

    char timestamp[24] = {0};
    manual_clock_format(timestamp, sizeof(timestamp));
    FILE *file = fopen(ATTENDANCE_FILE, "a");
    if (file == NULL) {
        ESP_LOGE(TAG, "Cannot append attendance record");
        return ATTENDANCE_ERROR;
    }
    const int written = fprintf(file, "%s,%u,%s\n", timestamp, person_id, method);
    fclose(file);
    if (written < 0) {
        ESP_LOGE(TAG, "Attendance write failed");
        return ATTENDANCE_ERROR;
    }

    s_last_person_id = person_id;
    s_last_record_time = now;
    s_has_last_record = true;
    manual_clock_persist();
    ESP_LOGI(TAG, "ATTENDANCE SAVED: %s | ID=%u | %s", timestamp, person_id, method);
    return ATTENDANCE_RECORDED;
}

esp_err_t attendance_clear(void)
{
    FILE *file = fopen(ATTENDANCE_FILE, "w");
    if (file == NULL) {
        ESP_LOGE(TAG, "Cannot clear attendance history");
        return ESP_FAIL;
    }
    fclose(file);
    s_has_last_record = false;
    s_last_person_id = 0;
    s_last_record_time = 0;
    ESP_LOGI(TAG, "Attendance history cleared");
    return ESP_OK;
}

size_t attendance_get_count(void)
{
    FILE *file = fopen(ATTENDANCE_FILE, "r");
    if (file == NULL) {
        return 0;
    }

    char line[80] = {0};
    size_t count = 0;
    while (fgets(line, sizeof(line), file) != NULL) {
        if (line[0] != '\0' && line[0] != '\n') {
            count++;
        }
    }
    fclose(file);
    return count;
}

bool attendance_format_at(size_t index, char *summary, size_t summary_size,
                          char *timestamp, size_t timestamp_size)
{
    if (summary == NULL || summary_size == 0 || timestamp == NULL || timestamp_size == 0) {
        return false;
    }

    FILE *file = fopen(ATTENDANCE_FILE, "r");
    if (file == NULL) {
        return false;
    }

    char line[80] = {0};
    size_t current = 0;
    bool found = false;
    while (fgets(line, sizeof(line), file) != NULL) {
        if (line[0] == '\0' || line[0] == '\n') {
            continue;
        }
        if (current++ == index) {
            found = true;
            break;
        }
    }
    fclose(file);
    if (!found) {
        return false;
    }

    unsigned int id = 0;
    char method[16] = {0};
    char saved_time[24] = {0};
    if (sscanf(line, "%23[^,],%u,%15s", saved_time, &id, method) != 3) {
        return false;
    }
    snprintf(summary, summary_size, "ID %u %s", id, method);
    snprintf(timestamp, timestamp_size, "%s", saved_time);
    return true;
}

void attendance_print_recent(size_t max_records)
{
    FILE *file = fopen(ATTENDANCE_FILE, "r");
    if (file == NULL) {
        ESP_LOGW(TAG, "No attendance history yet");
        return;
    }

    char records[10][80] = {{0}};
    if (max_records > 10) {
        max_records = 10;
    }
    size_t count = 0;
    char line[80] = {0};
    while (fgets(line, sizeof(line), file) != NULL) {
        if (line[0] == '\0') {
            continue;
        }
        if (count < max_records) {
            strncpy(records[count++], line, sizeof(records[0]) - 1);
        } else {
            memmove(records, records + 1, (max_records - 1) * sizeof(records[0]));
            strncpy(records[max_records - 1], line, sizeof(records[0]) - 1);
        }
    }
    fclose(file);

    ESP_LOGI(TAG, "----- ATTENDANCE HISTORY (%u latest) -----", (unsigned)count);
    for (size_t index = 0; index < count; index++) {
        ESP_LOGI(TAG, "%s", records[index]);
    }
    if (count == 0) {
        ESP_LOGI(TAG, "(empty)");
    }
}
