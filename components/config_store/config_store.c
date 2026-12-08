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
} app_config_v1_t;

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
            app_config_t loaded;
            memset(&loaded, 0, sizeof(loaded));
            ret = nvs_get_blob(handle, NVS_KEY_BLOB, &loaded, &len);
            nvs_close(handle);
            if (ret == ESP_OK && loaded.schema_version == 1) {
                loaded.schema_version = CONFIG_SCHEMA_VERSION;
                loaded.repeater_enabled = true;
                if (validate_loaded_config(&loaded)) {
                    s_cfg = loaded;
                    s_initialized = true;
                    config_store_save(&s_cfg);
                    ESP_LOGI(TAG, "Migrated NVS config schema v1 -> v2 cleanly (ap_ssid=%s)", s_cfg.ap_ssid);
                }
            } else if (ret == ESP_OK && validate_loaded_config(&loaded)) {
                s_cfg = loaded;
                ESP_LOGI(TAG, "Loaded config schema v%lu (provisioned=%d, ap_ssid=%s, repeater_enabled=%d)",
                         (unsigned long)s_cfg.schema_version, s_cfg.provisioned, s_cfg.ap_ssid, s_cfg.repeater_enabled);
            } else {
                ESP_LOGW(TAG, "Stored v2 config invalid; using safe defaults");
            }
            mbedtls_platform_zeroize(&loaded, sizeof(loaded));
        } else if (ret == ESP_OK && len == sizeof(app_config_v1_t)) {
            app_config_v1_t v1;
            memset(&v1, 0, sizeof(v1));
            ret = nvs_get_blob(handle, NVS_KEY_BLOB, &v1, &len);
            nvs_close(handle);
            if (ret == ESP_OK && v1.schema_version == 1) {
                app_config_t migrated;
                memset(&migrated, 0, sizeof(migrated));
                memcpy(&migrated, &v1, sizeof(app_config_v1_t));
                migrated.schema_version = CONFIG_SCHEMA_VERSION;
                migrated.repeater_enabled = true;
                if (validate_loaded_config(&migrated)) {
                    s_cfg = migrated;
                    s_initialized = true;
                    config_store_save(&s_cfg);
                    ESP_LOGI(TAG, "Migrated NVS config schema v1 -> v2 cleanly (ap_ssid=%s)", s_cfg.ap_ssid);
                }
                mbedtls_platform_zeroize(&migrated, sizeof(migrated));
            }
            mbedtls_platform_zeroize(&v1, sizeof(v1));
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
