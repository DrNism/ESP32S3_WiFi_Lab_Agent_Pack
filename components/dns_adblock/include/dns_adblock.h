#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADBLOCK_RECENT_MAX 20

typedef struct {
    char domain[64];
    uint32_t uptime_s;
} adblock_recent_t;

typedef struct {
    bool running;
    bool enabled;
    bool hybrid_adguard;
    char upstream_dns[16];
    uint32_t total_queries;
    uint32_t blocked_queries;
    uint32_t cache_hits;
    uint32_t builtin_rules;
    uint32_t synced_rules;
    size_t recent_count;
    adblock_recent_t recent[ADBLOCK_RECENT_MAX];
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
