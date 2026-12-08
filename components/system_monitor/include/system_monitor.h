#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FIRMWARE_VERSION_STR "0.1.0"
#define SYSMON_MAX_LOGS      100
#define SYSMON_LOG_MSG_LEN   160

typedef struct {
    uint32_t seq;
    uint32_t uptime_s;
    char time_str[12];
    char level[8];
    char message[SYSMON_LOG_MSG_LEN];
} sysmon_log_entry_t;

typedef struct {
    char model[24];
    uint16_t chip_rev;
    uint8_t cores;
    char firmware[16];
    char idf_version[32];
    char running_partition[16];
    bool time_synced;
    char local_time[32];
    uint32_t flash_mb;
    uint32_t psram_total;
    uint32_t psram_free;
    uint32_t heap_free;
    uint32_t heap_min;
    uint32_t uptime_seconds;
    float chip_temp_c;
    char reset_reason[32];
} sysmon_info_t;

typedef void (*sysmon_log_cb_t)(const char *level, const char *message);

esp_err_t system_monitor_init(void);
void system_monitor_start_sntp(void);
void system_monitor_set_log_cb(sysmon_log_cb_t cb);
void system_monitor_log(const char *level, const char *fmt, ...);
void system_monitor_get_info(sysmon_info_t *out_info);
size_t system_monitor_get_logs(sysmon_log_entry_t *out_entries, size_t max_entries);

#ifdef __cplusplus
}
#endif
