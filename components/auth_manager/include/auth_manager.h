#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AUTH_MIN_PASSWORD_LEN  12
#define AUTH_MAX_PASSWORD_LEN  64
#define AUTH_TOKEN_HEX_LEN     64 /* 32 random bytes = 64 hex chars */
#define AUTH_MAX_SESSIONS      4
#define AUTH_SESSION_TTL_S     1800 /* 30 minutes */

typedef struct {
    char session_id[AUTH_TOKEN_HEX_LEN + 1];
    char csrf_token[AUTH_TOKEN_HEX_LEN + 1];
} auth_session_tokens_t;

esp_err_t auth_manager_init(void);
bool auth_manager_is_provisioned(void);
esp_err_t auth_manager_setup_admin(const char *password, auth_session_tokens_t *out_tokens,
                                   char *err_buf, size_t err_len);
esp_err_t auth_manager_login(const char *password, auth_session_tokens_t *out_tokens,
                             bool *out_rate_limited, char *err_buf, size_t err_len);
esp_err_t auth_manager_change_password(const char *old_pass, const char *new_pass,
                                       char *err_buf, size_t err_len);
void auth_manager_logout(const char *session_id);
void auth_manager_invalidate_all_sessions(void);

bool auth_manager_validate_session(const char *session_id, char *out_csrf, size_t csrf_len);
bool auth_manager_validate_csrf(const char *session_id, const char *csrf_header);

#ifdef __cplusplus
}
#endif
