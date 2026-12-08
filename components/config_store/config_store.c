#include "config_store.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "config_store";
static const char *NVS_NAMESPACE = "wifi_lab_cfg";
static const char *NVS_KEY_BLOB = "app_cfg_v1";

static SemaphoreHandle_t s_cfg_mutex = NULL;
static app_config_t s_cfg;
static bool s_initialized = false;

typedef struct {
    uint32_t schema_version;
    bool provisioned;
    uint8_t admin_salt[CONFIG_SALT_LEN];
    uint8_t admin_hash[CONFIG_HASH_LEN];

    bool upstream_configured;
    char upstream_ssid[CONFIG_SSID_MAX_LEN + 1];
    char upstream_pass[CONFIG_PASS_MAX_LEN + 1];

    bool ap_enabled;
    char ap_ssid[CONFIG_SSID_MAX_LEN + 1];
    char ap_pass[CONFIG_PASS_MAX_LEN + 1];
    uint8_t ap_max_clients;

    char lan_ip[CONFIG_IP_STR_LEN];
    char lan_mask[CONFIG_IP_STR_LEN];
    char dhcp_start[CONFIG_IP_STR_LEN];
    char dhcp_end[CONFIG_IP_STR_LEN];

    bool auto_reconnect;
    bool repeater_enabled;
} app_config_v2_t;

typedef struct {
    uint32_t schema_version;
    bool provisioned;
    uint8_t admin_salt[CONFIG_SALT_LEN];
    uint8_t admin_hash[CONFIG_HASH_LEN];

    bool upstream_configured;
    char upstream_ssid[CONFIG_SSID_MAX_LEN + 1];
    char upstream_pass[CONFIG_PASS_MAX_LEN + 1];

    bool ap_enabled;
    char ap_ssid[CONFIG_SSID_MAX_LEN + 1];
    char ap_pass[CONFIG_PASS_MAX_LEN + 1];
    uint8_t ap_max_clients;

    char lan_ip[CONFIG_IP_STR_LEN];
    char lan_mask[CONFIG_IP_STR_LEN];
    char dhcp_start[CONFIG_IP_STR_LEN];
    char dhcp_end[CONFIG_IP_STR_LEN];

    bool auto_reconnect;
    bool repeater_enabled;

    wifi_backup_profile_t backup_profiles[CONFIG_MAX_PROFILES];
    uint8_t mac_filter_mode;
    uint8_t mac_rule_count;
    uint8_t mac_rules[CONFIG_MAX_MAC_RULES][6];
} app_config_v3_t;

typedef struct {
    uint32_t schema_version;
    bool provisioned;
    uint8_t admin_salt[CONFIG_SALT_LEN];
    uint8_t admin_hash[CONFIG_HASH_LEN];

    bool upstream_configured;
    char upstream_ssid[CONFIG_SSID_MAX_LEN + 1];
    char upstream_pass[CONFIG_PASS_MAX_LEN + 1];

    bool ap_enabled;
    char ap_ssid[CONFIG_SSID_MAX_LEN + 1];
    char ap_pass[CONFIG_PASS_MAX_LEN + 1];
    uint8_t ap_max_clients;

    char lan_ip[CONFIG_IP_STR_LEN];
    char lan_mask[CONFIG_IP_STR_LEN];
    char dhcp_start[CONFIG_IP_STR_LEN];
    char dhcp_end[CONFIG_IP_STR_LEN];

    bool auto_reconnect;
    bool repeater_enabled;

    wifi_backup_profile_t backup_profiles[CONFIG_MAX_PROFILES];
    uint8_t mac_filter_mode;
    uint8_t mac_rule_count;
    uint8_t mac_rules[CONFIG_MAX_MAC_RULES][6];

    char custom_dns[CONFIG_IP_STR_LEN];
    uint8_t wifi_tx_power_dbm;
    bool wifi_ps_disabled;
    uint8_t portmap_count;
    portmap_rule_t portmaps[CONFIG_MAX_PORTMAPS];
} app_config_v4_t;

typedef struct {
    uint32_t schema_version;
    bool provisioned;
    uint8_t admin_salt[CONFIG_SALT_LEN];
    uint8_t admin_hash[CONFIG_HASH_LEN];

    bool upstream_configured;
    char upstream_ssid[CONFIG_SSID_MAX_LEN + 1];
    char upstream_pass[CONFIG_PASS_MAX_LEN + 1];

    bool ap_enabled;
    char ap_ssid[CONFIG_SSID_MAX_LEN + 1];
    char ap_pass[CONFIG_PASS_MAX_LEN + 1];
    uint8_t ap_max_clients;

    char lan_ip[CONFIG_IP_STR_LEN];
    char lan_mask[CONFIG_IP_STR_LEN];
    char dhcp_start[CONFIG_IP_STR_LEN];
    char dhcp_end[CONFIG_IP_STR_LEN];

    bool auto_reconnect;
    bool repeater_enabled;

    wifi_backup_profile_t backup_profiles[CONFIG_MAX_PROFILES];
    uint8_t mac_filter_mode;
    uint8_t mac_rule_count;
    uint8_t mac_rules[CONFIG_MAX_MAC_RULES][6];

    char custom_dns[CONFIG_IP_STR_LEN];
    uint8_t wifi_tx_power_dbm;
    bool wifi_ps_disabled;
    uint8_t portmap_count;
    portmap_rule_t portmaps[CONFIG_MAX_PORTMAPS];

    bool adblock_enabled;
    bool adblock_hybrid_adguard;
    uint8_t adblock_block_count;
    char adblock_blocklist[CONFIG_MAX_ADBLOCK][CONFIG_DOMAIN_MAX_LEN];
    uint8_t adblock_allow_count;
    char adblock_allowlist[CONFIG_MAX_ALLOWLIST][CONFIG_DOMAIN_MAX_LEN];
} app_config_v5_t;

static void build_default_config(app_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->schema_version = CONFIG_SCHEMA_VERSION;
    cfg->provisioned = false;
    cfg->upstream_configured = false;

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(cfg->ap_ssid, sizeof(cfg->ap_ssid), "ESP32S3-WiFiLab-%02X%02X", mac[4], mac[5]);
    strlcpy(cfg->ap_pass, DEFAULT_ONBOARDING_AP_PASS, sizeof(cfg->ap_pass));
    cfg->ap_enabled = true;
    cfg->ap_max_clients = DEFAULT_AP_MAX_CLIENTS;

    strlcpy(cfg->lan_ip, DEFAULT_LAN_IP, sizeof(cfg->lan_ip));
    strlcpy(cfg->lan_mask, DEFAULT_LAN_MASK, sizeof(cfg->lan_mask));
    strlcpy(cfg->dhcp_start, DEFAULT_DHCP_START, sizeof(cfg->dhcp_start));
    strlcpy(cfg->dhcp_end, DEFAULT_DHCP_END, sizeof(cfg->dhcp_end));
    cfg->auto_reconnect = true;
    cfg->repeater_enabled = true;
    cfg->custom_dns[0] = '\0';
    cfg->wifi_tx_power_dbm = 19;
    cfg->wifi_ps_disabled = true;
    cfg->portmap_count = 0;
    cfg->adblock_enabled = true;
    cfg->adblock_hybrid_adguard = true;
    cfg->adblock_block_count = 0;
    cfg->adblock_allow_count = 0;
    cfg->sched_enabled = false;
    cfg->sched_off_hour = 23;
    cfg->sched_on_hour = 6;
    cfg->auto_reboot_enabled = false;
    cfg->auto_reboot_hour = 4;
}

static bool validate_loaded_config(const app_config_t *cfg)
{
    if (cfg->schema_version != CONFIG_SCHEMA_VERSION) {
        return false;
    }
    if (!config_validate_ssid(cfg->ap_ssid, false)) {
        return false;
    }
    if (!config_validate_wifi_password(cfg->ap_pass, false)) {
        return false;
    }
    if (cfg->ap_max_clients < 1 || cfg->ap_max_clients > 8) {
        return false;
    }
    if (cfg->mac_filter_mode > MAC_FILTER_ALLOWLIST || cfg->mac_rule_count > CONFIG_MAX_MAC_RULES) {
        return false;
    }
    if (cfg->wifi_tx_power_dbm < 8 || cfg->wifi_tx_power_dbm > 20) {
        return false;
    }
    if (cfg->portmap_count > CONFIG_MAX_PORTMAPS) {
        return false;
    }
    if (cfg->adblock_block_count > CONFIG_MAX_ADBLOCK || cfg->adblock_allow_count > CONFIG_MAX_ALLOWLIST) {
        return false;
    }
    if (cfg->sched_off_hour > 23 || cfg->sched_on_hour > 23 || cfg->auto_reboot_hour > 23) {
        return false;
    }
    if (cfg->custom_dns[0] != '\0' && !config_validate_ipv4(cfg->custom_dns, NULL)) {
        return false;
    }
    char err[64];
    if (!config_validate_lan_settings(cfg->lan_ip, cfg->lan_mask, cfg->dhcp_start, cfg->dhcp_end, err, sizeof(err))) {
        return false;
    }
    return true;
}

esp_err_t config_store_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition truncated or new version; erasing and reinitializing");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_cfg_mutex = xSemaphoreCreateMutex();
    if (!s_cfg_mutex) {
        return ESP_ERR_NO_MEM;
    }

    build_default_config(&s_cfg);

    nvs_handle_t handle;
    ret = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (ret == ESP_OK) {
        size_t len = 0;
        ret = nvs_get_blob(handle, NVS_KEY_BLOB, NULL, &len);
        if (ret == ESP_OK && len == sizeof(app_config_t)) {
            app_config_t *loaded = calloc(1, sizeof(app_config_t));
            if (loaded) {
                ret = nvs_get_blob(handle, NVS_KEY_BLOB, loaded, &len);
                nvs_close(handle);
                if (ret == ESP_OK && validate_loaded_config(loaded)) {
                    s_cfg = *loaded;
                    ESP_LOGI(TAG, "Loaded config schema v%lu (provisioned=%d, ap_ssid=%s, adblock=%d)",
                             (unsigned long)s_cfg.schema_version, s_cfg.provisioned, s_cfg.ap_ssid, s_cfg.adblock_enabled);
                } else {
                    ESP_LOGW(TAG, "Stored v5 config invalid; using safe defaults");
                }
                mbedtls_platform_zeroize(loaded, sizeof(app_config_t));
                free(loaded);
            } else {
                nvs_close(handle);
            }
        } else if (ret == ESP_OK && len == sizeof(app_config_v5_t)) {
            app_config_v5_t *old5 = calloc(1, sizeof(app_config_v5_t));
            app_config_t *migrated = calloc(1, sizeof(app_config_t));
            if (old5 && migrated) {
                ret = nvs_get_blob(handle, NVS_KEY_BLOB, old5, &len);
                nvs_close(handle);
                if (ret == ESP_OK && old5->schema_version == 5) {
                    memcpy(migrated, old5, sizeof(app_config_v5_t));
                    migrated->schema_version = CONFIG_SCHEMA_VERSION;
                    migrated->sched_enabled = false;
                    migrated->sched_off_hour = 23;
                    migrated->sched_on_hour = 6;
                    migrated->auto_reboot_enabled = false;
                    migrated->auto_reboot_hour = 4;
                    if (validate_loaded_config(migrated)) {
                        s_cfg = *migrated;
                        s_initialized = true;
                        config_store_save(&s_cfg);
                        ESP_LOGI(TAG, "Migrated NVS config schema v5 -> v%d cleanly (ap_ssid=%s)",
                                 CONFIG_SCHEMA_VERSION, s_cfg.ap_ssid);
                    }
                }
            } else {
                nvs_close(handle);
            }
            if (old5) { mbedtls_platform_zeroize(old5, sizeof(app_config_v5_t)); free(old5); }
            if (migrated) { mbedtls_platform_zeroize(migrated, sizeof(app_config_t)); free(migrated); }
        } else if (ret == ESP_OK && len == sizeof(app_config_v4_t)) {
            app_config_v4_t *old4 = calloc(1, sizeof(app_config_v4_t));
            app_config_t *migrated = calloc(1, sizeof(app_config_t));
            if (old4 && migrated) {
                ret = nvs_get_blob(handle, NVS_KEY_BLOB, old4, &len);
                nvs_close(handle);
                if (ret == ESP_OK && old4->schema_version == 4) {
                    memcpy(migrated, old4, sizeof(app_config_v4_t));
                    migrated->schema_version = CONFIG_SCHEMA_VERSION;
                    migrated->adblock_enabled = true;
                    migrated->adblock_hybrid_adguard = true;
                    migrated->adblock_block_count = 0;
                    migrated->adblock_allow_count = 0;
                    if (validate_loaded_config(migrated)) {
                        s_cfg = *migrated;
                        s_initialized = true;
                        config_store_save(&s_cfg);
                        ESP_LOGI(TAG, "Migrated NVS config schema v4 -> v%d cleanly (ap_ssid=%s)",
                                 CONFIG_SCHEMA_VERSION, s_cfg.ap_ssid);
                    }
                }
            } else {
                nvs_close(handle);
            }
            if (old4) { mbedtls_platform_zeroize(old4, sizeof(app_config_v4_t)); free(old4); }
            if (migrated) { mbedtls_platform_zeroize(migrated, sizeof(app_config_t)); free(migrated); }
        } else if (ret == ESP_OK && len == sizeof(app_config_v3_t)) {
            app_config_v3_t *old3 = calloc(1, sizeof(app_config_v3_t));
            app_config_t *migrated = calloc(1, sizeof(app_config_t));
            if (old3 && migrated) {
                ret = nvs_get_blob(handle, NVS_KEY_BLOB, old3, &len);
                nvs_close(handle);
                if (ret == ESP_OK && old3->schema_version == 3) {
                    memcpy(migrated, old3, sizeof(app_config_v3_t));
                    migrated->schema_version = CONFIG_SCHEMA_VERSION;
                    migrated->custom_dns[0] = '\0';
                    migrated->wifi_tx_power_dbm = 19;
                    migrated->wifi_ps_disabled = true;
                    migrated->portmap_count = 0;
                    migrated->adblock_enabled = true;
                    migrated->adblock_hybrid_adguard = true;
                    if (validate_loaded_config(migrated)) {
                        s_cfg = *migrated;
                        s_initialized = true;
                        config_store_save(&s_cfg);
                        ESP_LOGI(TAG, "Migrated NVS config schema v3 -> v%d cleanly (ap_ssid=%s)",
                                 CONFIG_SCHEMA_VERSION, s_cfg.ap_ssid);
                    }
                }
            } else {
                nvs_close(handle);
            }
            if (old3) { mbedtls_platform_zeroize(old3, sizeof(app_config_v3_t)); free(old3); }
            if (migrated) { mbedtls_platform_zeroize(migrated, sizeof(app_config_t)); free(migrated); }
        } else {
            nvs_close(handle);
            ESP_LOGW(TAG, "Stored config schema mismatch (ret=%s, len=%u); using safe defaults",
                     esp_err_to_name(ret), (unsigned)len);
        }
    } else {
        ESP_LOGI(TAG, "No existing NVS config; starting in unprovisioned setup mode (AP=%s)", s_cfg.ap_ssid);
    }

    s_initialized = true;
    return ESP_OK;
}

esp_err_t config_store_get(app_config_t *out_cfg)
{
    if (!s_initialized || !out_cfg) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    *out_cfg = s_cfg;
    xSemaphoreGive(s_cfg_mutex);
    return ESP_OK;
}

esp_err_t config_store_save(const app_config_t *cfg)
{
    if (!s_initialized || !cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!validate_loaded_config(cfg)) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    nvs_handle_t handle;
    esp_err_t ret = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (ret == ESP_OK) {
        ret = nvs_set_blob(handle, NVS_KEY_BLOB, cfg, sizeof(app_config_t));
        if (ret == ESP_OK) {
            ret = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (ret == ESP_OK) {
        s_cfg = *cfg;
        ESP_LOGI(TAG, "Config committed to NVS (provisioned=%d, ap_ssid=%s)", s_cfg.provisioned, s_cfg.ap_ssid);
    } else {
        ESP_LOGE(TAG, "Failed to commit config to NVS: %s", esp_err_to_name(ret));
    }
    xSemaphoreGive(s_cfg_mutex);
    return ret;
}

esp_err_t config_store_factory_reset(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    nvs_handle_t handle;
    esp_err_t ret = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (ret == ESP_OK) {
        nvs_erase_all(handle);
        ret = nvs_commit(handle);
        nvs_close(handle);
    }
    mbedtls_platform_zeroize(&s_cfg, sizeof(s_cfg));
    build_default_config(&s_cfg);
    xSemaphoreGive(s_cfg_mutex);
    ESP_LOGW(TAG, "Factory reset completed; NVS config erased");
    return ret;
}

bool config_validate_ssid(const char *ssid, bool allow_empty)
{
    if (!ssid) {
        return false;
    }
    size_t len = strlen(ssid);
    if (len == 0) {
        return allow_empty;
    }
    return len <= CONFIG_SSID_MAX_LEN;
}

bool config_validate_wifi_password(const char *pass, bool allow_empty)
{
    if (!pass) {
        return false;
    }
    size_t len = strlen(pass);
    if (len == 0) {
        return allow_empty;
    }
    return (len >= 8 && len <= 63);
}

bool config_validate_ipv4(const char *ip_str, uint32_t *out_host_order)
{
    if (!ip_str || strlen(ip_str) < 7 || strlen(ip_str) > 15) {
        return false;
    }
    struct in_addr addr;
    if (inet_pton(AF_INET, ip_str, &addr) != 1) {
        return false;
    }
    if (out_host_order) {
        *out_host_order = ntohl(addr.s_addr);
    }
    return true;
}

static bool is_rfc1918_ip(uint32_t ip)
{
    /* 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16 */
    if ((ip & 0xFF000000U) == 0x0A000000U) return true;
    if ((ip & 0xFFF00000U) == 0xAC100000U) return true;
    if ((ip & 0xFFFF0000U) == 0xC0A80000U) return true;
    return false;
}

bool config_validate_lan_settings(const char *ip_s, const char *mask_s,
                                  const char *start_s, const char *end_s,
                                  char *err_buf, size_t err_buf_len)
{
    uint32_t ip = 0, mask = 0, start = 0, end = 0;
    if (!config_validate_ipv4(ip_s, &ip)) {
        snprintf(err_buf, err_buf_len, "LAN IP khong hop le");
        return false;
    }
    if (!is_rfc1918_ip(ip)) {
        snprintf(err_buf, err_buf_len, "LAN IP phai thuoc dai private RFC1918");
        return false;
    }
    if (!config_validate_ipv4(mask_s, &mask)) {
        snprintf(err_buf, err_buf_len, "Subnet mask khong hop le");
        return false;
    }
    /* Verify contiguous netmask between /16 and /28 */
    uint32_t inv = ~mask;
    if (mask == 0 || (inv & (inv + 1)) != 0 || mask < 0xFFFF0000U || mask > 0xFFFFFFF0U) {
        snprintf(err_buf, err_buf_len, "Subnet mask phai nam trong khoang /16 den /28");
        return false;
    }
    if (!config_validate_ipv4(start_s, &start) || !config_validate_ipv4(end_s, &end)) {
        snprintf(err_buf, err_buf_len, "Dai DHCP start/end khong hop le");
        return false;
    }
    uint32_t net = ip & mask;
    uint32_t bcast = net | (~mask);
    if (ip == net || ip == bcast) {
        snprintf(err_buf, err_buf_len, "LAN IP khong the la dia chi mang hoac broadcast");
        return false;
    }
    if ((start & mask) != net || (end & mask) != net) {
        snprintf(err_buf, err_buf_len, "Dai DHCP phai cung subnet voi LAN IP");
        return false;
    }
    if (start <= net || end >= bcast || start > end) {
        snprintf(err_buf, err_buf_len, "Dai DHCP start phai nho hon hoac bang end va trong host range");
        return false;
    }
    if (ip >= start && ip <= end) {
        snprintf(err_buf, err_buf_len, "LAN IP khong duoc nam trong dai cap phat DHCP");
        return false;
    }
    return true;
}

bool config_parse_mac(const char *mac_str, uint8_t out_mac[6])
{
    if (!mac_str || !out_mac || strlen(mac_str) != 17) {
        return false;
    }
    unsigned int b[6];
    if (sscanf(mac_str, "%02x:%02x:%02x:%02x:%02x:%02x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (b[i] > 0xFF) return false;
        out_mac[i] = (uint8_t)b[i];
    }
    return true;
}
