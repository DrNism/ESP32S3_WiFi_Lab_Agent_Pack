#include "app_core.h"
#include "system_monitor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"

static SemaphoreHandle_t s_mutex = NULL;
static app_state_t s_state = APP_STATE_UNPROVISIONED;
static char s_last_reason[128] = "Boot";
static app_event_cb_t s_event_cb = NULL;

static app_job_t s_jobs[APP_MAX_JOBS];
static uint32_t s_job_counter = 0;

const char *app_core_state_str(app_state_t st)
{
    switch (st) {
    case APP_STATE_UNPROVISIONED:       return "UNPROVISIONED";
    case APP_STATE_AP_MANAGEMENT_READY: return "AP_MANAGEMENT_READY";
    case APP_STATE_SCANNING:            return "SCANNING";
    case APP_STATE_CONNECTING_UPSTREAM: return "CONNECTING_UPSTREAM";
    case APP_STATE_UPSTREAM_CONNECTED:  return "UPSTREAM_CONNECTED";
    case APP_STATE_NAT_STARTING:        return "NAT_STARTING";
    case APP_STATE_REPEATER_ONLINE:     return "REPEATER_ONLINE";
    case APP_STATE_UPSTREAM_DEGRADED:   return "UPSTREAM_DEGRADED";
    case APP_STATE_RECONNECTING:        return "RECONNECTING";
    case APP_STATE_CONFIG_ROLLBACK:     return "CONFIG_ROLLBACK";
    case APP_STATE_ERROR_RECOVERY:      return "ERROR_RECOVERY";
    default:                            return "UNKNOWN";
    }
}

const char *app_job_state_str(job_state_t st)
{
    switch (st) {
    case JOB_STATE_QUEUED:  return "queued";
    case JOB_STATE_RUNNING: return "running";
    case JOB_STATE_DONE:    return "done";
    case JOB_STATE_FAILED:  return "failed";
    default:                return "unknown";
    }
}

esp_err_t app_core_init(void)
{
    if (s_mutex) {
        return ESP_OK;
    }
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) {
        return ESP_ERR_NO_MEM;
    }
    memset(s_jobs, 0, sizeof(s_jobs));
    return ESP_OK;
}

void app_core_set_event_cb(app_event_cb_t cb)
{
    s_event_cb = cb;
}

void app_core_emit_event(const char *event_type, const char *json_data)
{
    if (s_event_cb && event_type && json_data) {
        s_event_cb(event_type, json_data);
    }
}

void app_core_set_state(app_state_t new_state, const char *reason)
{
    if (!s_mutex) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    app_state_t old_state = s_state;
    s_state = new_state;
    if (reason) {
        strlcpy(s_last_reason, reason, sizeof(s_last_reason));
    }
    xSemaphoreGive(s_mutex);

    if (old_state != new_state) {
        system_monitor_log("info", "State: %s -> %s (%s)",
                           app_core_state_str(old_state),
                           app_core_state_str(new_state),
                           reason ? reason : "");
    }

    char payload[192];
    snprintf(payload, sizeof(payload), "{\"app_state\":\"%s\"}", app_core_state_str(new_state));
    app_core_emit_event("status", payload);
}

app_state_t app_core_get_state(void)
{
    if (!s_mutex) {
        return s_state;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    app_state_t st = s_state;
    xSemaphoreGive(s_mutex);
    return st;
}

void app_core_get_last_transition(char *out_reason, size_t len)
{
    if (!s_mutex || !out_reason || len == 0) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    strlcpy(out_reason, s_last_reason, len);
    xSemaphoreGive(s_mutex);
}

esp_err_t app_job_create(const char *type, char *out_job_id, size_t id_len)
{
    if (!s_mutex || !type || !out_job_id) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    /* Find free slot or oldest finished slot */
    int slot = -1;
    uint32_t oldest_ts = UINT32_MAX;
    for (int i = 0; i < APP_MAX_JOBS; i++) {
        if (!s_jobs[i].in_use) {
            slot = i;
            break;
        }
        if ((s_jobs[i].state == JOB_STATE_DONE || s_jobs[i].state == JOB_STATE_FAILED) &&
            s_jobs[i].updated_s < oldest_ts) {
            oldest_ts = s_jobs[i].updated_s;
            slot = i;
        }
    }
    if (slot < 0) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_NO_MEM;
    }

    if (s_jobs[slot].result_json) {
        free(s_jobs[slot].result_json);
        s_jobs[slot].result_json = NULL;
    }

    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000ULL);
    uint32_t num = ++s_job_counter;
    memset(&s_jobs[slot], 0, sizeof(app_job_t));
    s_jobs[slot].in_use = true;
    snprintf(s_jobs[slot].job_id, sizeof(s_jobs[slot].job_id), "%s-%03lu", type, (unsigned long)num);
    strlcpy(s_jobs[slot].type, type, sizeof(s_jobs[slot].type));
    s_jobs[slot].state = JOB_STATE_QUEUED;
    s_jobs[slot].progress = 0;
    strlcpy(s_jobs[slot].message, "Queued", sizeof(s_jobs[slot].message));
    s_jobs[slot].created_s = now;
    s_jobs[slot].updated_s = now;

    strlcpy(out_job_id, s_jobs[slot].job_id, id_len);
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

void app_job_update(const char *job_id, job_state_t state, uint8_t progress,
                    const char *message, const char *result_json)
{
    if (!s_mutex || !job_id) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < APP_MAX_JOBS; i++) {
        if (s_jobs[i].in_use && strcmp(s_jobs[i].job_id, job_id) == 0) {
            s_jobs[i].state = state;
            s_jobs[i].progress = progress;
            s_jobs[i].updated_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
            if (message) {
                strlcpy(s_jobs[i].message, message, sizeof(s_jobs[i].message));
            }
            if (result_json) {
                if (s_jobs[i].result_json) {
                    free(s_jobs[i].result_json);
                }
                s_jobs[i].result_json = strdup(result_json);
            }
            break;
        }
    }
    xSemaphoreGive(s_mutex);

    char ws_payload[192];
    snprintf(ws_payload, sizeof(ws_payload),
             "{\"job_id\":\"%s\",\"progress\":%u,\"state\":\"%s\"}",
             job_id, (unsigned)progress, app_job_state_str(state));
    app_core_emit_event("job", ws_payload);
}

bool app_job_get(const char *job_id, app_job_t *out_copy, char **out_result_dup)
{
    if (!s_mutex || !job_id || !out_copy) {
        return false;
    }
    bool found = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < APP_MAX_JOBS; i++) {
        if (s_jobs[i].in_use && strcmp(s_jobs[i].job_id, job_id) == 0) {
            *out_copy = s_jobs[i];
            out_copy->result_json = NULL;
            if (out_result_dup) {
                *out_result_dup = s_jobs[i].result_json ? strdup(s_jobs[i].result_json) : NULL;
            }
            found = true;
            break;
        }
    }
    xSemaphoreGive(s_mutex);
    return found;
}

bool app_job_has_active_of_type(const char *type)
{
    if (!s_mutex || !type) {
        return false;
    }
    bool active = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < APP_MAX_JOBS; i++) {
        if (s_jobs[i].in_use &&
            strcmp(s_jobs[i].type, type) == 0 &&
            (s_jobs[i].state == JOB_STATE_QUEUED || s_jobs[i].state == JOB_STATE_RUNNING)) {
            active = true;
            break;
        }
    }
    xSemaphoreGive(s_mutex);
    return active;
}
