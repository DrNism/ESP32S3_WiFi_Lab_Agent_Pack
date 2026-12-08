#include "system_monitor.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_ota_ops.h"
#include "driver/temperature_sensor.h"

static const char *TAG = "sysmon";

static SemaphoreHandle_t s_log_mutex = NULL;
static sysmon_log_entry_t s_ring[SYSMON_MAX_LOGS];
static size_t s_head = 0;
static size_t s_count = 0;
static uint32_t s_seq = 0;
static sysmon_log_cb_t s_log_cb = NULL;
static uint32_t s_flash_mb = 0;
static bool s_sntp_started = false;
static temperature_sensor_handle_t s_tsens = NULL;

static bool is_time_synced(void)
{
    time_t now = 0;
    time(&now);
    return now > 1700000000; /* > 2023-11 */
}

void system_monitor_start_sntp(void)
{
    if (s_sntp_started) return;
    s_sntp_started = true;
    setenv("TZ", "ICT-7", 1);
    tzset();
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    esp_sntp_init();
    system_monitor_log("info", "SNTP time sync started (UTC+7)");
}

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "POWERON";
    case ESP_RST_EXT:       return "EXT_PIN";
    case ESP_RST_SW:        return "SW_RESET";
    case ESP_RST_PANIC:     return "PANIC";
    case ESP_RST_INT_WDT:   return "INT_WDT";
    case ESP_RST_TASK_WDT:  return "TASK_WDT";
    case ESP_RST_WDT:       return "OTHER_WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_USB:       return "USB_RESET";
    default:                return "UNKNOWN";
    }
}

esp_err_t system_monitor_init(void)
{
    if (s_log_mutex) {
        return ESP_OK;
    }
    s_log_mutex = xSemaphoreCreateMutex();
    if (!s_log_mutex) {
        return ESP_ERR_NO_MEM;
    }
    uint32_t flash_bytes = 0;
    if (esp_flash_get_size(NULL, &flash_bytes) == ESP_OK) {
        s_flash_mb = flash_bytes / (1024 * 1024);
    }
    temperature_sensor_config_t tcfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
    if (temperature_sensor_install(&tcfg, &s_tsens) == ESP_OK) {
        temperature_sensor_enable(s_tsens);
    }
    system_monitor_log("info", "System monitor initialized (Flash=%luMB, PSRAM=%uMB)",
                       (unsigned long)s_flash_mb,
                       (unsigned)(esp_psram_is_initialized() ? esp_psram_get_size() / (1024 * 1024) : 0));
    return ESP_OK;
}

void system_monitor_set_log_cb(sysmon_log_cb_t cb)
{
    s_log_cb = cb;
}

void system_monitor_log(const char *level, const char *fmt, ...)
{
    if (!s_log_mutex || !level || !fmt) {
        return;
    }

    char msg[SYSMON_LOG_MSG_LEN];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    /* Mirror to serial console at matching level */
    if (strcmp(level, "error") == 0) {
        ESP_LOGE(TAG, "%s", msg);
    } else if (strcmp(level, "warn") == 0) {
        ESP_LOGW(TAG, "%s", msg);
    } else {
        ESP_LOGI(TAG, "%s", msg);
    }

    xSemaphoreTake(s_log_mutex, portMAX_DELAY);
    sysmon_log_entry_t *slot = &s_ring[s_head];
    slot->seq = ++s_seq;
    slot->uptime_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
    if (is_time_synced()) {
        time_t now = 0;
        struct tm ti;
        time(&now);
        localtime_r(&now, &ti);
        strftime(slot->time_str, sizeof(slot->time_str), "%H:%M:%S", &ti);
    } else {
        slot->time_str[0] = '\0';
    }
    strlcpy(slot->level, level, sizeof(slot->level));
    strlcpy(slot->message, msg, sizeof(slot->message));
    s_head = (s_head + 1) % SYSMON_MAX_LOGS;
    if (s_count < SYSMON_MAX_LOGS) {
        s_count++;
    }
    xSemaphoreGive(s_log_mutex);

    if (s_log_cb) {
        s_log_cb(level, msg);
    }
}

void system_monitor_get_info(sysmon_info_t *out_info)
{
    if (!out_info) {
        return;
    }
    memset(out_info, 0, sizeof(*out_info));
    esp_chip_info_t chip;
    esp_chip_info(&chip);

    strlcpy(out_info->model, "ESP32-S3", sizeof(out_info->model));
    out_info->chip_rev = chip.revision;
    out_info->cores = chip.cores;
    strlcpy(out_info->firmware, FIRMWARE_VERSION_STR, sizeof(out_info->firmware));
    strlcpy(out_info->idf_version, esp_get_idf_version(), sizeof(out_info->idf_version));
    const esp_partition_t *running = esp_ota_get_running_partition();
    strlcpy(out_info->running_partition, running ? running->label : "unknown", sizeof(out_info->running_partition));
    out_info->time_synced = is_time_synced();
    if (out_info->time_synced) {
        time_t now = 0;
        struct tm ti;
        time(&now);
        localtime_r(&now, &ti);
        strftime(out_info->local_time, sizeof(out_info->local_time), "%Y-%m-%d %H:%M:%S", &ti);
    } else {
        strlcpy(out_info->local_time, "Chua dong bo NTP", sizeof(out_info->local_time));
    }
    out_info->flash_mb = s_flash_mb;
    out_info->psram_total = esp_psram_is_initialized() ? (uint32_t)esp_psram_get_size() : 0;
    out_info->psram_free = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    out_info->heap_free = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    out_info->heap_min = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    out_info->uptime_seconds = (uint32_t)(esp_timer_get_time() / 1000000ULL);
    out_info->chip_temp_c = 0.0f;
    if (s_tsens) {
        temperature_sensor_get_celsius(s_tsens, &out_info->chip_temp_c);
    }
    strlcpy(out_info->reset_reason, reset_reason_str(esp_reset_reason()), sizeof(out_info->reset_reason));
}

size_t system_monitor_get_logs(sysmon_log_entry_t *out_entries, size_t max_entries)
{
    if (!s_log_mutex || !out_entries || max_entries == 0) {
        return 0;
    }
    xSemaphoreTake(s_log_mutex, portMAX_DELAY);
    size_t to_copy = s_count < max_entries ? s_count : max_entries;
    size_t start_idx = (s_head + SYSMON_MAX_LOGS - to_copy) % SYSMON_MAX_LOGS;
    for (size_t i = 0; i < to_copy; i++) {
        out_entries[i] = s_ring[(start_idx + i) % SYSMON_MAX_LOGS];
    }
    xSemaphoreGive(s_log_mutex);
    return to_copy;
}
