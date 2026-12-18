#include <string.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"

#include "manual_clock.h"
#include "wifi_time.h"

/* Wi-Fi credentials live in wifi_time_config.h, which is git-ignored.
 * Copy wifi_time_config.h.example to wifi_time_config.h and fill it in.
 * Without that file the firmware still builds and runs on its local clock. */
#if __has_include("wifi_time_config.h")
#include "wifi_time_config.h"
#else
#pragma message("wifi_time_config.h not found: building without Wi-Fi time sync")
#define CDP_WIFI_SSID ""
#define CDP_WIFI_PASSWORD ""
#endif

#define WIFI_FAILED_THRESHOLD 5

static const char *TAG = "wifi_time";
static bool s_started;
static bool s_sntp_started;
static bool s_wifi_running;
static bool s_stop_requested;
static volatile bool s_time_synced;
static volatile wifi_time_state_t s_state = WIFI_TIME_NOT_CONFIGURED;
static int s_retry_count;

static void time_sync_cb(struct timeval *tv)
{
    (void)tv;
    if (!s_time_synced) {
        s_time_synced = true;
        s_state = WIFI_TIME_SYNCED;
        manual_clock_mark_synced();
        ESP_LOGI(TAG, "NTP time synchronized");
    }
}

static void start_sntp(void)
{
    if (s_sntp_started) {
        return;
    }
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    sntp_set_time_sync_notification_cb(time_sync_cb);
    esp_sntp_init();
    s_sntp_started = true;
    s_state = WIFI_TIME_SYNCING;
    ESP_LOGI(TAG, "NTP synchronization started");
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    if (s_stop_requested) {
        return;
    }
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_set_max_tx_power(44);
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = event_data;
        s_retry_count++;
        if (s_retry_count >= WIFI_FAILED_THRESHOLD && s_state == WIFI_TIME_CONNECTING) {
            s_state = WIFI_TIME_FAILED;
        }
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason=%d), retry %d", event->reason, s_retry_count);
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        s_retry_count = 0;
        const ip_event_got_ip_t *event = event_data;
        ESP_LOGI(TAG, "Wi-Fi connected, IP: " IPSTR, IP2STR(&event->ip_info.ip));
        start_sntp();
    }
}

void wifi_time_start(void)
{
    if (s_started) {
        return;
    }
    s_started = true;
    if (CDP_WIFI_SSID[0] == '\0') {
        s_state = WIFI_TIME_NOT_CONFIGURED;
        ESP_LOGW(TAG, "Wi-Fi SSID is empty; configure wifi_time_config.h");
        return;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                         &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                         &wifi_event_handler, NULL, NULL));

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));
    wifi_config_t config = {0};
    strlcpy((char *)config.sta.ssid, CDP_WIFI_SSID, sizeof(config.sta.ssid));
    strlcpy((char *)config.sta.password, CDP_WIFI_PASSWORD, sizeof(config.sta.password));
    config.sta.threshold.authmode = CDP_WIFI_PASSWORD[0] == '\0' ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    config.sta.pmf_cfg.capable = true;
    config.sta.pmf_cfg.required = false;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
    s_wifi_running = true;
    s_state = WIFI_TIME_CONNECTING;
    ESP_LOGI(TAG, "Connecting to configured Wi-Fi network");
}

bool wifi_time_is_synced(void)
{
    return s_time_synced;
}

wifi_time_state_t wifi_time_get_state(void)
{
    return s_state;
}

void wifi_time_stop(void)
{
    if (!s_wifi_running) {
        return;
    }
    s_stop_requested = true;
    if (s_sntp_started) {
        esp_sntp_stop();
    }
    const esp_err_t stop_result = esp_wifi_stop();
    const esp_err_t deinit_result = esp_wifi_deinit();
    ESP_LOGI(TAG, "Wi-Fi stopped after time sync: stop=%s deinit=%s",
             esp_err_to_name(stop_result), esp_err_to_name(deinit_result));
    s_wifi_running = false;
}
