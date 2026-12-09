#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DIAG_LATENCY_HIST_LEN 60

typedef struct {
    uint32_t uptime_s;
    int32_t latency_ms;
    bool ok;
} diag_latency_sample_t;

typedef struct {
    char state[24]; /* unknown, reachable, unreachable */
    int32_t last_check_ms;
    uint32_t last_check_uptime_s;
} internet_status_t;

esp_err_t diagnostics_init(void);
void diagnostics_get_internet_status(internet_status_t *out_status);
size_t diagnostics_get_latency_history(diag_latency_sample_t *out_samples, size_t max_samples);
esp_err_t diagnostics_send_wol(const uint8_t mac[6]);

/* Async diagnostic jobs */
esp_err_t diagnostics_start_ping(const char *job_id, const char *host, uint8_t count);
esp_err_t diagnostics_start_dns(const char *job_id, const char *hostname);
esp_err_t diagnostics_start_http(const char *job_id, const char *url, uint32_t timeout_ms);
esp_err_t diagnostics_start_speedtest(const char *job_id, const char *url, uint32_t timeout_ms);

/* Input validation */
bool diagnostics_validate_host(const char *host);
bool diagnostics_validate_url(const char *url);

#ifdef __cplusplus
}
#endif
