#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "nvs.h"

#include "manual_clock.h"

static const char *TAG = "manual_clock";
static bool s_synced;

static time_t build_baseline(void)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char month_text[4] = {0};
    int day = 0;
    int year = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    sscanf(__DATE__, "%3s %d %d", month_text, &day, &year);
    sscanf(__TIME__, "%d:%d:%d", &hour, &minute, &second);
    const char *position = strstr(months, month_text);
    struct tm build_time = {
        .tm_year = year - 1900,
        .tm_mon = position != NULL ? (int)((position - months) / 3) : 0,
        .tm_mday = day,
        .tm_hour = hour,
        .tm_min = minute,
        .tm_sec = second,
        .tm_isdst = -1,
    };
    return mktime(&build_time);
}

static time_t load_saved_epoch(void)
{
    nvs_handle_t handle;
    uint64_t value = 0;
    if (nvs_open("cdp_clock", NVS_READONLY, &handle) != ESP_OK) {
        return 0;
    }
    if (nvs_get_u64(handle, "epoch", &value) != ESP_OK) {
        value = 0;
    }
    nvs_close(handle);
    return (time_t)value;
}

void manual_clock_persist(void)
{
    nvs_handle_t handle;
    if (nvs_open("cdp_clock", NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    nvs_set_u64(handle, "epoch", (uint64_t)time(NULL));
    nvs_commit(handle);
    nvs_close(handle);
}

void manual_clock_init(void)
{
    setenv("TZ", "ICT-7", 1);
    tzset();

    time_t baseline = build_baseline();
    const time_t saved = load_saved_epoch();
    if (saved > baseline) {
        baseline = saved;
    }

    const time_t now = time(NULL);
    struct tm current = {0};
    localtime_r(&now, &current);
    if (current.tm_year < (2024 - 1900)) {
        const struct timeval tv = {.tv_sec = baseline};
        settimeofday(&tv, NULL);
        char text[24] = {0};
        manual_clock_format(text, sizeof(text));
        ESP_LOGI(TAG, "System clock restored to %s (%s)", text,
                 saved > 0 ? "last saved time" : "firmware build time");
    }
}

void manual_clock_mark_synced(void)
{
    s_synced = true;
    manual_clock_persist();
}

bool manual_clock_is_synced(void)
{
    return s_synced;
}

time_t manual_clock_now(void)
{
    return time(NULL);
}

void manual_clock_format(char *buffer, size_t buffer_size)
{
    const time_t now = manual_clock_now();
    const struct tm *local_time = localtime(&now);
    if (local_time != NULL) {
        strftime(buffer, buffer_size, "%Y-%m-%d %H:%M:%S", local_time);
    }
}

bool manual_clock_is_valid(void)
{
    const time_t now = manual_clock_now();
    struct tm local_time = {0};
    localtime_r(&now, &local_time);
    return local_time.tm_year >= (2024 - 1900);
}
