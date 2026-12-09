#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADBLOCK_RECENT_MAX    20
#define ADBLOCK_QLOG_MAX      40
#define ADBLOCK_TOP_MAX       12

typedef struct {
    char domain[64];
    uint32_t uptime_s;
} adblock_recent_t;

typedef struct {
    char client_ip[16];
    char domain[64];
    char action[10]; /* allowed, blocked, cached */
    uint32_t uptime_s;
} adblock_qlog_entry_t;

typedef struct {
    char domain[64];
    uint32_t count;
    bool blocked;
} adblock_top_domain_t;

typedef struct {
    bool running;
    bool enabled;
    bool hybrid_adguard;
    bool persisted_spiffs;
    char upstream_dns[16];
    uint32_t total_queries;
    uint32_t blocked_queries;
    uint32_t cache_hits;
    uint32_t builtin_rules;
    uint32_t synced_rules;
    size_t recent_count;
    adblock_recent_t recent[ADBLOCK_RECENT_MAX];
    size_t qlog_count;
    adblock_qlog_entry_t qlog[ADBLOCK_QLOG_MAX];
    size_t top_count;
    adblock_top_domain_t top[ADBLOCK_TOP_MAX];
} adblock_stats_t;

esp_err_t dns_adblock_init(void);
bool dns_adblock_is_running(void);
void dns_adblock_set_upstream_dns(const char *ip_str);
void dns_adblock_set_lan_ip(const char *ip_str);
esp_err_t dns_adblock_start_sync(const char *job_id, const char *url);
void dns_adblock_reload_config(void);
void dns_adblock_get_stats(adblock_stats_t *out_stats);
void dns_adblock_reset_stats(void);

#ifdef __cplusplus
}
#endif
