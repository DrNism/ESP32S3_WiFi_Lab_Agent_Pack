#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_STATE_UNPROVISIONED = 0,
    APP_STATE_AP_MANAGEMENT_READY,
    APP_STATE_SCANNING,
    APP_STATE_CONNECTING_UPSTREAM,
    APP_STATE_UPSTREAM_CONNECTED,
    APP_STATE_NAT_STARTING,
    APP_STATE_REPEATER_ONLINE,
    APP_STATE_UPSTREAM_DEGRADED,
    APP_STATE_RECONNECTING,
    APP_STATE_CONFIG_ROLLBACK,
    APP_STATE_ERROR_RECOVERY
} app_state_t;

typedef enum {
    JOB_STATE_QUEUED = 0,
    JOB_STATE_RUNNING,
    JOB_STATE_DONE,
    JOB_STATE_FAILED
} job_state_t;

#define JOB_ID_MAX_LEN      32
#define JOB_TYPE_MAX_LEN    24
#define JOB_MSG_MAX_LEN     160
#define JOB_RESULT_MAX_LEN  6144
#define APP_MAX_JOBS        10

typedef struct {
    bool in_use;
    char job_id[JOB_ID_MAX_LEN];
    char type[JOB_TYPE_MAX_LEN];
    job_state_t state;
    uint8_t progress;
    char message[JOB_MSG_MAX_LEN];
    char *result_json; /* heap/PSRAM allocated JSON string, optional */
    uint32_t created_s;
    uint32_t updated_s;
} app_job_t;

typedef void (*app_event_cb_t)(const char *event_type, const char *json_data);

esp_err_t app_core_init(void);
void app_core_set_event_cb(app_event_cb_t cb);
void app_core_emit_event(const char *event_type, const char *json_data);

void app_core_set_state(app_state_t new_state, const char *reason);
app_state_t app_core_get_state(void);
const char *app_core_state_str(app_state_t st);
void app_core_get_last_transition(char *out_reason, size_t len);

/* Async Job Registry */
esp_err_t app_job_create(const char *type, char *out_job_id, size_t id_len);
void app_job_update(const char *job_id, job_state_t state, uint8_t progress,
                    const char *message, const char *result_json);
bool app_job_get(const char *job_id, app_job_t *out_copy, char **out_result_dup);
bool app_job_has_active_of_type(const char *type);
const char *app_job_state_str(job_state_t st);

#ifdef __cplusplus
}
#endif
