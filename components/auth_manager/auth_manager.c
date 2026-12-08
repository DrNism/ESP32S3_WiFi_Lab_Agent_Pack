#include "auth_manager.h"
#include "config_store.h"
#include "system_monitor.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"

#define PBKDF2_ITERATIONS     10000
#define LOGIN_WINDOW_S        60
#define LOGIN_MAX_FAILS       5
#define LOGIN_LOCKOUT_S       60

typedef struct {
    bool active;
    char session_id[AUTH_TOKEN_HEX_LEN + 1];
    char csrf_token[AUTH_TOKEN_HEX_LEN + 1];
    uint32_t last_seen_s;
} session_entry_t;

static SemaphoreHandle_t s_mutex = NULL;
static session_entry_t s_sessions[AUTH_MAX_SESSIONS];

/* Simple rate-limit window for login attempts */
static uint32_t s_fail_window_start_s = 0;
static uint32_t s_fail_count = 0;
static uint32_t s_lockout_until_s = 0;

static uint32_t now_seconds(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000ULL);
}

static void gen_hex_token(char *out_hex, size_t bytes_len)
{
    uint8_t raw[32];
    if (bytes_len > sizeof(raw)) bytes_len = sizeof(raw);
    esp_fill_random(raw, bytes_len);
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < bytes_len; i++) {
        out_hex[i * 2]     = hex[(raw[i] >> 4) & 0x0F];
        out_hex[i * 2 + 1] = hex[raw[i] & 0x0F];
    }
    out_hex[bytes_len * 2] = '\0';
    mbedtls_platform_zeroize(raw, sizeof(raw));
}

static bool ct_memcmp(const uint8_t *a, const uint8_t *b, size_t len)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < len; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static esp_err_t hash_password(const char *password, const uint8_t *salt, uint8_t *out_hash)
{
    int ret = mbedtls_pkcs5_pbkdf2_hmac_ext(
        MBEDTLS_MD_SHA256,
        (const unsigned char *)password, strlen(password),
        salt, CONFIG_SALT_LEN,
        PBKDF2_ITERATIONS,
        CONFIG_HASH_LEN, out_hash);
    return (ret == 0) ? ESP_OK : ESP_FAIL;
}

static bool create_session_locked(auth_session_tokens_t *out_tokens)
{
    uint32_t now = now_seconds();
    int slot = -1;
    uint32_t oldest = UINT32_MAX;

    for (int i = 0; i < AUTH_MAX_SESSIONS; i++) {
        if (s_sessions[i].active && (now - s_sessions[i].last_seen_s) > AUTH_SESSION_TTL_S) {
            mbedtls_platform_zeroize(&s_sessions[i], sizeof(s_sessions[i]));
        }
        if (!s_sessions[i].active) {
            slot = i;
            break;
        }
        if (s_sessions[i].last_seen_s < oldest) {
            oldest = s_sessions[i].last_seen_s;
            slot = i;
        }
    }
    if (slot < 0) {
        return false;
    }

    s_sessions[slot].active = true;
    gen_hex_token(s_sessions[slot].session_id, 32);
    gen_hex_token(s_sessions[slot].csrf_token, 32);
    s_sessions[slot].last_seen_s = now;

    if (out_tokens) {
        strlcpy(out_tokens->session_id, s_sessions[slot].session_id, sizeof(out_tokens->session_id));
        strlcpy(out_tokens->csrf_token, s_sessions[slot].csrf_token, sizeof(out_tokens->csrf_token));
    }
    return true;
}

esp_err_t auth_manager_init(void)
{
    if (s_mutex) return ESP_OK;
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;
    memset(s_sessions, 0, sizeof(s_sessions));
    return ESP_OK;
}

bool auth_manager_is_provisioned(void)
{
    app_config_t cfg;
    if (config_store_get(&cfg) != ESP_OK) return false;
    bool prov = cfg.provisioned;
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return prov;
}

esp_err_t auth_manager_setup_admin(const char *password, auth_session_tokens_t *out_tokens,
                                   char *err_buf, size_t err_len)
{
    if (!password) {
        snprintf(err_buf, err_len, "Thieu mat khau quan tri");
        return ESP_ERR_INVALID_ARG;
    }
    size_t plen = strlen(password);
    if (plen < AUTH_MIN_PASSWORD_LEN || plen > AUTH_MAX_PASSWORD_LEN) {
        snprintf(err_buf, err_len, "Mat khau quan tri phai tu %d den %d ky tu",
                 AUTH_MIN_PASSWORD_LEN, AUTH_MAX_PASSWORD_LEN);
        return ESP_ERR_INVALID_ARG;
    }

    app_config_t cfg;
    config_store_get(&cfg);
    if (cfg.provisioned) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        snprintf(err_buf, err_len, "Thiet bi da duoc thiet lap quan tri vien");
        return ESP_ERR_INVALID_STATE;
    }

    esp_fill_random(cfg.admin_salt, sizeof(cfg.admin_salt));
    esp_err_t ret = hash_password(password, cfg.admin_salt, cfg.admin_hash);
    if (ret != ESP_OK) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        snprintf(err_buf, err_len, "Loi bam mat khau");
        return ret;
    }

    cfg.provisioned = true;
    ret = config_store_save(&cfg);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (ret != ESP_OK) {
        snprintf(err_buf, err_len, "Khong the luu cau hinh vao NVS");
        return ret;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    create_session_locked(out_tokens);
    xSemaphoreGive(s_mutex);

    system_monitor_log("info", "First-boot admin setup completed");
    return ESP_OK;
}

esp_err_t auth_manager_login(const char *password, auth_session_tokens_t *out_tokens,
                             bool *out_rate_limited, char *err_buf, size_t err_len)
{
    if (out_rate_limited) *out_rate_limited = false;
    if (!password || !s_mutex) {
        snprintf(err_buf, err_len, "Thieu mat khau");
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t now = now_seconds();
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_lockout_until_s > now) {
        uint32_t rem = s_lockout_until_s - now;
        xSemaphoreGive(s_mutex);
        if (out_rate_limited) *out_rate_limited = true;
        snprintf(err_buf, err_len, "Qua nhieu lan thu sai. Vui long thu lai sau %lu giay", (unsigned long)rem);
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreGive(s_mutex);

    app_config_t cfg;
    config_store_get(&cfg);
    if (!cfg.provisioned) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        snprintf(err_buf, err_len, "Can thiet lap mat khau lan dau");
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t computed[CONFIG_HASH_LEN];
    esp_err_t ret = hash_password(password, cfg.admin_salt, computed);
    bool match = (ret == ESP_OK) && ct_memcmp(computed, cfg.admin_hash, CONFIG_HASH_LEN);
    mbedtls_platform_zeroize(computed, sizeof(computed));
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (!match) {
        if (s_fail_window_start_s == 0 || (now - s_fail_window_start_s) > LOGIN_WINDOW_S) {
            s_fail_window_start_s = now;
            s_fail_count = 1;
        } else {
            s_fail_count++;
        }
        if (s_fail_count >= LOGIN_MAX_FAILS) {
            s_lockout_until_s = now + LOGIN_LOCKOUT_S;
            s_fail_count = 0;
            system_monitor_log("warn", "Login rate limit triggered (%ds lockout)", LOGIN_LOCKOUT_S);
        }
        xSemaphoreGive(s_mutex);
        snprintf(err_buf, err_len, "Mat khau quan tri khong dung");
        return ESP_ERR_INVALID_ARG;
    }

    s_fail_count = 0;
    s_lockout_until_s = 0;
    create_session_locked(out_tokens);
    xSemaphoreGive(s_mutex);

    system_monitor_log("info", "Admin login succeeded");
    return ESP_OK;
}

esp_err_t auth_manager_change_password(const char *old_pass, const char *new_pass,
                                       char *err_buf, size_t err_len)
{
    if (!old_pass || !new_pass) {
        snprintf(err_buf, err_len, "Thieu mat khau cu hoac moi");
        return ESP_ERR_INVALID_ARG;
    }
    size_t nlen = strlen(new_pass);
    if (nlen < AUTH_MIN_PASSWORD_LEN || nlen > AUTH_MAX_PASSWORD_LEN) {
        snprintf(err_buf, err_len, "Mat khau moi phai tu %d den %d ky tu",
                 AUTH_MIN_PASSWORD_LEN, AUTH_MAX_PASSWORD_LEN);
        return ESP_ERR_INVALID_ARG;
    }

    app_config_t cfg;
    config_store_get(&cfg);
    if (!cfg.provisioned) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        snprintf(err_buf, err_len, "Chua thiet lap quan tri vien");
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t computed[CONFIG_HASH_LEN];
    esp_err_t ret = hash_password(old_pass, cfg.admin_salt, computed);
    bool match = (ret == ESP_OK) && ct_memcmp(computed, cfg.admin_hash, CONFIG_HASH_LEN);
    mbedtls_platform_zeroize(computed, sizeof(computed));
    if (!match) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        snprintf(err_buf, err_len, "Mat khau hien tai khong dung");
        return ESP_ERR_INVALID_ARG;
    }

    esp_fill_random(cfg.admin_salt, sizeof(cfg.admin_salt));
    ret = hash_password(new_pass, cfg.admin_salt, cfg.admin_hash);
    if (ret == ESP_OK) {
        ret = config_store_save(&cfg);
    }
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (ret != ESP_OK) {
        snprintf(err_buf, err_len, "Loi luu mat khau moi");
        return ret;
    }

    auth_manager_invalidate_all_sessions();
    system_monitor_log("info", "Admin password changed; all sessions invalidated");
    return ESP_OK;
}

void auth_manager_logout(const char *session_id)
{
    if (!session_id || !s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < AUTH_MAX_SESSIONS; i++) {
        if (s_sessions[i].active && strcmp(s_sessions[i].session_id, session_id) == 0) {
            mbedtls_platform_zeroize(&s_sessions[i], sizeof(s_sessions[i]));
            break;
        }
    }
    xSemaphoreGive(s_mutex);
}

void auth_manager_invalidate_all_sessions(void)
{
    if (!s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    mbedtls_platform_zeroize(s_sessions, sizeof(s_sessions));
    xSemaphoreGive(s_mutex);
}

bool auth_manager_validate_session(const char *session_id, char *out_csrf, size_t csrf_len)
{
    if (!session_id || session_id[0] == '\0' || !s_mutex) {
        return false;
    }
    uint32_t now = now_seconds();
    bool valid = false;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < AUTH_MAX_SESSIONS; i++) {
        if (!s_sessions[i].active) continue;
        if ((now - s_sessions[i].last_seen_s) > AUTH_SESSION_TTL_S) {
            mbedtls_platform_zeroize(&s_sessions[i], sizeof(s_sessions[i]));
            continue;
        }
        if (ct_memcmp((const uint8_t *)s_sessions[i].session_id,
                      (const uint8_t *)session_id, AUTH_TOKEN_HEX_LEN)) {
            s_sessions[i].last_seen_s = now;
            if (out_csrf && csrf_len > 0) {
                strlcpy(out_csrf, s_sessions[i].csrf_token, csrf_len);
            }
            valid = true;
            break;
        }
    }
    xSemaphoreGive(s_mutex);
    return valid;
}

bool auth_manager_validate_csrf(const char *session_id, const char *csrf_header)
{
    if (!session_id || !csrf_header || strlen(csrf_header) != AUTH_TOKEN_HEX_LEN) {
        return false;
    }
    char expected[AUTH_TOKEN_HEX_LEN + 1];
    if (!auth_manager_validate_session(session_id, expected, sizeof(expected))) {
        return false;
    }
    bool ok = ct_memcmp((const uint8_t *)expected, (const uint8_t *)csrf_header, AUTH_TOKEN_HEX_LEN);
    mbedtls_platform_zeroize(expected, sizeof(expected));
    return ok;
}
