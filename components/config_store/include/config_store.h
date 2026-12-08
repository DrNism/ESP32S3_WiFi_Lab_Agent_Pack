#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONFIG_SCHEMA_VERSION 6
#define CONFIG_SSID_MAX_LEN   32
#define CONFIG_PASS_MAX_LEN   64
#define CONFIG_IP_STR_LEN     16
#define CONFIG_SALT_LEN       16
#define CONFIG_HASH_LEN       32
#define CONFIG_MAX_PROFILES   3
#define CONFIG_MAX_MAC_RULES  8
#define CONFIG_MAX_PORTMAPS   8
#define CONFIG_MAX_ADBLOCK    16
#define CONFIG_MAX_ALLOWLIST  12
#define CONFIG_DOMAIN_MAX_LEN 48

typedef struct {
    uint8_t proto; /* 6 = TCP, 17 = UDP */
    uint16_t ext_port;
    char int_ip[CONFIG_IP_STR_LEN];
    uint16_t int_port;
    char desc[24];
} portmap_rule_t;

typedef enum {
    MAC_FILTER_DISABLED = 0,
    MAC_FILTER_BLOCKLIST = 1,
    MAC_FILTER_ALLOWLIST = 2
} mac_filter_mode_t;

typedef struct {
    bool in_use;
    char ssid[CONFIG_SSID_MAX_LEN + 1];
    char pass[CONFIG_PASS_MAX_LEN + 1];
} wifi_backup_profile_t;

#define DEFAULT_ONBOARDING_AP_PASS "WiFiLab1234"
#define DEFAULT_LAN_IP             "192.168.50.1"
#define DEFAULT_LAN_MASK           "255.255.255.0"
#define DEFAULT_DHCP_START         "192.168.50.100"
#define DEFAULT_DHCP_END           "192.168.50.180"
#define DEFAULT_AP_MAX_CLIENTS     4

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

    /* v3 additions */
    wifi_backup_profile_t backup_profiles[CONFIG_MAX_PROFILES];
    uint8_t mac_filter_mode;
    uint8_t mac_rule_count;
    uint8_t mac_rules[CONFIG_MAX_MAC_RULES][6];

    /* v4 pro networking & RF additions */
    char custom_dns[CONFIG_IP_STR_LEN]; /* empty = auto ISP DNS */
    uint8_t wifi_tx_power_dbm;          /* 8..20 dBm */
    bool wifi_ps_disabled;              /* true = WIFI_PS_NONE (low latency) */
    uint8_t portmap_count;
    portmap_rule_t portmaps[CONFIG_MAX_PORTMAPS];

    /* v5 Hybrid DNS AdBlocker */
    bool adblock_enabled;
    bool adblock_hybrid_adguard;
    uint8_t adblock_block_count;
    char adblock_blocklist[CONFIG_MAX_ADBLOCK][CONFIG_DOMAIN_MAX_LEN];
    uint8_t adblock_allow_count;
    char adblock_allowlist[CONFIG_MAX_ALLOWLIST][CONFIG_DOMAIN_MAX_LEN];

    /* v6 Scheduler (NTP UTC+7) */
    bool sched_enabled;
    uint8_t sched_off_hour;      /* 0..23 */
    uint8_t sched_on_hour;       /* 0..23 */
    bool auto_reboot_enabled;
    uint8_t auto_reboot_hour;    /* 0..23 */
} app_config_t;

esp_err_t config_store_init(void);
esp_err_t config_store_get(app_config_t *out_cfg);
esp_err_t config_store_save(const app_config_t *cfg);
esp_err_t config_store_factory_reset(void);

/* Validation helpers (always enforced on device) */
bool config_validate_ssid(const char *ssid, bool allow_empty);
bool config_validate_wifi_password(const char *pass, bool allow_empty);
bool config_validate_ipv4(const char *ip_str, uint32_t *out_host_order);
bool config_validate_lan_settings(const char *ip, const char *mask,
                                  const char *dhcp_start, const char *dhcp_end,
                                  char *err_buf, size_t err_buf_len);
bool config_parse_mac(const char *mac_str, uint8_t out_mac[6]);

#ifdef __cplusplus
}
#endif
