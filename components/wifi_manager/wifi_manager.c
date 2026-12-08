#include "wifi_manager.h"
#include "app_core.h"
#include "system_monitor.h"
#include "dns_adblock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/lwip_napt.h"
#include "lwip/tcpip.h"
#include "dhcpserver/dhcpserver.h"
#include "cJSON.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "wifi_mgr";

typedef enum {
    WM_MSG_STA_DISCONNECTED = 1,
    WM_MSG_STA_GOT_IP,
    WM_MSG_STA_LOST_IP,
    WM_MSG_SCAN_DONE,
    WM_MSG_CMD_SCAN,
    WM_MSG_CMD_CONNECT,
    WM_MSG_CMD_APPLY_CONFIG,
    WM_MSG_CMD_SET_REPEATER,
    WM_MSG_CMD_CHECK_MAC_ACL,
    WM_MSG_CMD_APPLY_PRO,
    WM_MSG_CMD_RESTART,
    WM_MSG_RECONNECT_TICK
} wm_msg_type_t;

typedef struct {
    wm_msg_type_t type;
    uint8_t reason;
    char job_id[JOB_ID_MAX_LEN];
    app_config_t *pending_cfg;
    bool test_upstream;
} wm_msg_t;

typedef struct {
    bool active;
    uint8_t mac[6];
    uint16_t aid;
    uint32_t connect_s;
} tracked_client_t;

static esp_netif_t *s_ap_netif = NULL;
static esp_netif_t *s_sta_netif = NULL;
static QueueHandle_t s_queue = NULL;
static SemaphoreHandle_t s_mutex = NULL;

static wifi_runtime_status_t s_status;
static tracked_client_t s_clients[WIFI_MGR_MAX_CLIENTS];
static wifi_client_history_t s_client_hist[WIFI_MGR_MAX_HISTORY];
static size_t s_client_hist_cnt = 0;
static bool s_sched_sleep_active = false;
static wifi_scan_item_t s_scan_results[WIFI_MGR_MAX_SCAN_RESULTS];
static size_t s_scan_count = 0;
static uint32_t s_scan_ts_s = 0;
static uint32_t s_scan_dur_ms = 0;
static int64_t s_scan_start_us = 0;
static char s_active_scan_job[JOB_ID_MAX_LEN] = {0};

static rssi_sample_t s_rssi_hist[WIFI_MGR_RSSI_HISTORY_LEN];
static size_t s_rssi_head = 0;
static size_t s_rssi_count = 0;

/* Transactional apply state */
static bool s_apply_in_progress = false;
static char s_apply_job_id[JOB_ID_MAX_LEN] = {0};
static app_config_t s_backup_cfg;
static app_config_t s_candidate_cfg;
static int64_t s_apply_deadline_us = 0;

/* Reconnect backoff state */
static bool s_sta_connecting = false;
static bool s_sta_connected = false;
static bool s_nat_active = false;
static uint32_t s_backoff_ms = 2000;
static int64_t s_next_reconnect_us = 0;
static uint32_t s_auth_fail_count = 0;
static int s_active_profile_idx = -1; /* -1 = primary, 0..2 = backup_profiles */
static uint32_t s_active_lan_ip_host = 0;
static uint32_t s_active_lan_mask_host = 0;

/* Track applied portmaps so we can cleanly remove old rules before re-applying */
static portmap_rule_t s_applied_pm[CONFIG_MAX_PORTMAPS];
static uint8_t s_applied_pm_count = 0;

static void apply_rf_settings(const app_config_t *cfg)
{
    if (cfg->wifi_tx_power_dbm >= 8 && cfg->wifi_tx_power_dbm < 20) {
        int8_t power_qdbm = (int8_t)(cfg->wifi_tx_power_dbm * 4);
        esp_wifi_set_max_tx_power(power_qdbm);
    }
    if (cfg->wifi_ps_disabled) {
        esp_wifi_set_ps(WIFI_PS_NONE);
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.wifi_tx_power_dbm = cfg->wifi_tx_power_dbm;
    s_status.wifi_ps_disabled = cfg->wifi_ps_disabled;
    xSemaphoreGive(s_mutex);
}

static void sync_portmap_rules(const app_config_t *cfg)
{
    LOCK_TCPIP_CORE();
    for (uint8_t i = 0; i < s_applied_pm_count; i++) {
        ip_portmap_remove(s_applied_pm[i].proto, s_applied_pm[i].ext_port);
    }
    s_applied_pm_count = 0;

    if (s_nat_active && s_sta_netif && cfg->portmap_count > 0) {
        esp_netif_ip_info_t sta_ip;
        if (esp_netif_get_ip_info(s_sta_netif, &sta_ip) == ESP_OK && sta_ip.ip.addr != 0) {
            for (uint8_t i = 0; i < cfg->portmap_count && i < CONFIG_MAX_PORTMAPS; i++) {
                u32_t daddr = ipaddr_addr(cfg->portmaps[i].int_ip);
                if (daddr != IPADDR_NONE && cfg->portmaps[i].ext_port > 0 && cfg->portmaps[i].int_port > 0) {
                    if (ip_portmap_add(cfg->portmaps[i].proto, sta_ip.ip.addr,
                                       cfg->portmaps[i].ext_port, daddr, cfg->portmaps[i].int_port)) {
                        s_applied_pm[s_applied_pm_count++] = cfg->portmaps[i];
                    }
                }
            }
        }
    }
    UNLOCK_TCPIP_CORE();
    if (s_applied_pm_count > 0) {
        system_monitor_log("info", "Applied %u NAPT port forwarding rules", (unsigned)s_applied_pm_count);
    }
}

static const char *auth_mode_str(wifi_auth_mode_t m)
{
    switch (m) {
    case WIFI_AUTH_OPEN:            return "OPEN";
    case WIFI_AUTH_WEP:             return "WEP";
    case WIFI_AUTH_WPA_PSK:         return "WPA_PSK";
    case WIFI_AUTH_WPA2_PSK:        return "WPA2_PSK";
    case WIFI_AUTH_WPA_WPA2_PSK:    return "WPA_WPA2_PSK";
    case WIFI_AUTH_WPA3_PSK:        return "WPA3_PSK";
    case WIFI_AUTH_WPA2_WPA3_PSK:   return "WPA2_WPA3_PSK";
    case WIFI_AUTH_ENTERPRISE:      return "ENTERPRISE";
    default:                        return "OTHER";
    }
}

static const char *disconnect_reason_str(uint8_t r)
{
    switch (r) {
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return "Sai mat khau hoac loi xac thuc Wi-Fi upstream";
    case WIFI_REASON_NO_AP_FOUND:
        return "Khong tim thay mang Wi-Fi upstream (SSID)";
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_ASSOC_EXPIRE:
        return "Khong the ket noi (association failed) voi router upstream";
    case WIFI_REASON_BEACON_TIMEOUT:
        return "Mat tin hieu beacon tu router upstream";
    default:
        return "Mat ket noi voi Wi-Fi upstream";
    }
}

static bool is_auth_failure_reason(uint8_t r)
{
    return (r == WIFI_REASON_AUTH_FAIL ||
            r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
            r == WIFI_REASON_HANDSHAKE_TIMEOUT ||
            r == WIFI_REASON_MIC_FAILURE);
}

static bool subnets_overlap(uint32_t ip1, uint32_t mask1, uint32_t ip2, uint32_t mask2)
{
    uint32_t net1 = ip1 & mask1;
    uint32_t net2 = ip2 & mask2;
    uint32_t common_mask = mask1 & mask2;
    return (net1 & common_mask) == (net2 & common_mask);
}

static esp_err_t configure_ap_netif_ip_and_dhcp(const char *ip_s, const char *mask_s,
                                                const char *start_s, const char *end_s,
                                                const esp_ip4_addr_t *upstream_dns)
{
    esp_netif_ip_info_t ip_info;
    memset(&ip_info, 0, sizeof(ip_info));
    ip_info.ip.addr = ipaddr_addr(ip_s);
    ip_info.gw.addr = ipaddr_addr(ip_s);
    ip_info.netmask.addr = ipaddr_addr(mask_s);

    esp_netif_dhcps_stop(s_ap_netif);

    esp_err_t ret = esp_netif_set_ip_info(s_ap_netif, &ip_info);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_set_ip_info failed: %s", esp_err_to_name(ret));
        esp_netif_dhcps_start(s_ap_netif);
        return ret;
    }

    dhcps_lease_t lease;
    memset(&lease, 0, sizeof(lease));
    lease.enable = true;
    lease.start_ip.addr = ipaddr_addr(start_s);
    lease.end_ip.addr = ipaddr_addr(end_s);
    ret = esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET,
                                 ESP_NETIF_REQUESTED_IP_ADDRESS,
                                 &lease, sizeof(lease));
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to set DHCP lease range: %s", esp_err_to_name(ret));
    }

    char dns_str[16] = "";
    if (upstream_dns && upstream_dns->addr != 0) {
        esp_netif_dns_info_t dns;
        memset(&dns, 0, sizeof(dns));
        dns.ip.type = ESP_IPADDR_TYPE_V4;
        dns.ip.u_addr.ip4.addr = upstream_dns->addr;
        esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &dns);

        dhcps_offer_t offer_dns = OFFER_DNS;
        esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET,
                               ESP_NETIF_DOMAIN_NAME_SERVER,
                               &offer_dns, sizeof(offer_dns));
        esp_ip4addr_ntoa(upstream_dns, dns_str, sizeof(dns_str));
    } else {
        /* Do NOT advertise ESP32 LAN IP as DNS when no DNS proxy is active */
        dhcps_offer_t offer_dns = 0;
        esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET,
                               ESP_NETIF_DOMAIN_NAME_SERVER,
                               &offer_dns, sizeof(offer_dns));
    }

    ret = esp_netif_dhcps_start(s_ap_netif);
    if (ret != ESP_OK && ret != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
        ESP_LOGE(TAG, "esp_netif_dhcps_start failed: %s", esp_err_to_name(ret));
        return ret;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    strlcpy(s_status.lan_ip, ip_s, sizeof(s_status.lan_ip));
    strlcpy(s_status.lan_mask, mask_s, sizeof(s_status.lan_mask));
    strlcpy(s_status.dhcp_start, start_s, sizeof(s_status.dhcp_start));
    strlcpy(s_status.dhcp_end, end_s, sizeof(s_status.dhcp_end));
    strlcpy(s_status.ap_dns, dns_str, sizeof(s_status.ap_dns));
    s_active_lan_ip_host = ntohl(ip_info.ip.addr);
    s_active_lan_mask_host = ntohl(ip_info.netmask.addr);
    xSemaphoreGive(s_mutex);

    dns_adblock_set_lan_ip(ip_s);
    system_monitor_log("info", "AP LAN configured: %s/%s DHCP %s-%s DNS=%s",
                       ip_s, mask_s, start_s, end_s, dns_str[0] ? dns_str : "(none)");
    return ESP_OK;
}

static esp_err_t apply_ap_wifi_config(const app_config_t *cfg)
{
    wifi_config_t ap_cfg;
    memset(&ap_cfg, 0, sizeof(ap_cfg));
    strlcpy((char *)ap_cfg.ap.ssid, cfg->ap_ssid, sizeof(ap_cfg.ap.ssid));
    ap_cfg.ap.ssid_len = strlen(cfg->ap_ssid);
    strlcpy((char *)ap_cfg.ap.password, cfg->ap_pass, sizeof(ap_cfg.ap.password));
    ap_cfg.ap.max_connection = cfg->ap_max_clients;
    ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap_cfg.ap.pmf_cfg.required = false;

    esp_err_t ret = esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
    mbedtls_platform_zeroize(&ap_cfg, sizeof(ap_cfg));
    if (ret == ESP_OK) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_status.ap_enabled = cfg->ap_enabled;
        strlcpy(s_status.ap_ssid, cfg->ap_ssid, sizeof(s_status.ap_ssid));
        xSemaphoreGive(s_mutex);
    }
    return ret;
}

static bool is_mac_allowed_on_softap(const app_config_t *cfg, const uint8_t mac[6])
{
    if (cfg->mac_filter_mode == MAC_FILTER_DISABLED) {
        return true;
    }
    bool listed = false;
    for (uint8_t i = 0; i < cfg->mac_rule_count && i < CONFIG_MAX_MAC_RULES; i++) {
        if (memcmp(cfg->mac_rules[i], mac, 6) == 0) {
            listed = true;
            break;
        }
    }
    if (cfg->mac_filter_mode == MAC_FILTER_BLOCKLIST) {
        return !listed;
    }
    /* MAC_FILTER_ALLOWLIST: if list is empty, allow all to avoid self-lockout */
    if (cfg->mac_rule_count == 0) {
        return true;
    }
    return listed;
}

static void enforce_softap_mac_acl_now(void)
{
    app_config_t cfg;
    config_store_get(&cfg);
    if (cfg.mac_filter_mode == MAC_FILTER_DISABLED) {
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < WIFI_MGR_MAX_CLIENTS; i++) {
        if (s_clients[i].active && !is_mac_allowed_on_softap(&cfg, s_clients[i].mac)) {
            uint16_t aid = s_clients[i].aid;
            uint8_t mac[6];
            memcpy(mac, s_clients[i].mac, 6);
            xSemaphoreGive(s_mutex);
            system_monitor_log("warn", "SoftAP MAC ACL rejected %02X:%02X:%02X:%02X:%02X:%02X",
                               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
            esp_wifi_deauth_sta(aid);
            xSemaphoreTake(s_mutex, portMAX_DELAY);
        }
    }
    xSemaphoreGive(s_mutex);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

static esp_err_t apply_sta_creds_and_connect(const char *ssid, const char *pass)
{
    if (!ssid || ssid[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }

    wifi_config_t sta_cfg;
    memset(&sta_cfg, 0, sizeof(sta_cfg));
    strlcpy((char *)sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid));
    strlcpy((char *)sta_cfg.sta.password, pass ? pass : "", sizeof(sta_cfg.sta.password));
    sta_cfg.sta.threshold.authmode = (!pass || pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    sta_cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    sta_cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    esp_err_t ret = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    mbedtls_platform_zeroize(&sta_cfg, sizeof(sta_cfg));
    if (ret != ESP_OK) {
        return ret;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    strlcpy(s_status.sta_state, "connecting", sizeof(s_status.sta_state));
    strlcpy(s_status.sta_ssid, ssid, sizeof(s_status.sta_ssid));
    s_status.sta_last_error[0] = '\0';
    xSemaphoreGive(s_mutex);

    s_sta_connecting = true;
    app_core_set_state(APP_STATE_CONNECTING_UPSTREAM, "Connecting to upstream Wi-Fi");
    return esp_wifi_connect();
}

static esp_err_t apply_sta_wifi_config_and_connect(const app_config_t *cfg)
{
    if (!cfg->upstream_configured || cfg->upstream_ssid[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    s_active_profile_idx = -1;
    return apply_sta_creds_and_connect(cfg->upstream_ssid, cfg->upstream_pass);
}

static void disable_nat_if_active(void)
{
    if (s_nat_active && s_ap_netif) {
        esp_err_t ret = esp_netif_napt_disable(s_ap_netif);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "esp_netif_napt_disable returned %s", esp_err_to_name(ret));
        }
        s_nat_active = false;
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_status.nat_enabled = false;
        strlcpy(s_status.nat_state, "inactive", sizeof(s_status.nat_state));
        xSemaphoreGive(s_mutex);
        system_monitor_log("info", "IPv4 NAPT disabled");
    }
}

static void enable_nat_for_upstream(void)
{
    if (!s_sta_netif || !s_ap_netif) {
        return;
    }

    esp_netif_ip_info_t sta_ip;
    if (esp_netif_get_ip_info(s_sta_netif, &sta_ip) != ESP_OK || sta_ip.ip.addr == 0) {
        ESP_LOGW(TAG, "Cannot enable NAT: STA has no IPv4");
        return;
    }

    app_core_set_state(APP_STATE_NAT_STARTING, "Configuring subnet, DNS, and NAPT");

    app_config_t cfg;
    config_store_get(&cfg);

    uint32_t wan_ip = ntohl(sta_ip.ip.addr);
    uint32_t wan_mask = ntohl(sta_ip.netmask.addr);
    uint32_t lan_ip = 0, lan_mask = 0;
    config_validate_ipv4(cfg.lan_ip, &lan_ip);
    config_validate_ipv4(cfg.lan_mask, &lan_mask);

    char use_ip[16], use_mask[16], use_start[16], use_end[16];
    strlcpy(use_ip, cfg.lan_ip, sizeof(use_ip));
    strlcpy(use_mask, cfg.lan_mask, sizeof(use_mask));
    strlcpy(use_start, cfg.dhcp_start, sizeof(use_start));
    strlcpy(use_end, cfg.dhcp_end, sizeof(use_end));

    bool adjusted = false;
    if (subnets_overlap(wan_ip, wan_mask, lan_ip, lan_mask)) {
        static const struct {
            const char *ip;
            const char *start;
            const char *end;
        } fallbacks[] = {
            { "192.168.50.1", "192.168.50.100", "192.168.50.180" },
            { "192.168.60.1", "192.168.60.100", "192.168.60.180" },
            { "10.77.50.1",   "10.77.50.100",   "10.77.50.180"   },
            { "172.24.50.1",  "172.24.50.100",  "172.24.50.180"  }
        };
        for (size_t i = 0; i < sizeof(fallbacks) / sizeof(fallbacks[0]); i++) {
            uint32_t cand_ip = 0;
            config_validate_ipv4(fallbacks[i].ip, &cand_ip);
            if (!subnets_overlap(wan_ip, wan_mask, cand_ip, 0xFFFFFF00U)) {
                strlcpy(use_ip, fallbacks[i].ip, sizeof(use_ip));
                strlcpy(use_mask, "255.255.255.0", sizeof(use_mask));
                strlcpy(use_start, fallbacks[i].start, sizeof(use_start));
                strlcpy(use_end, fallbacks[i].end, sizeof(use_end));
                adjusted = true;
                system_monitor_log("warn", "Upstream subnet overlapped LAN; auto-switched LAN to %s/24", use_ip);
                break;
            }
        }
    }

    /* Determine upstream DNS for forwarding / direct offer */
    esp_netif_dns_info_t sta_dns;
    memset(&sta_dns, 0, sizeof(sta_dns));
    esp_ip4_addr_t upstream_dns = { .addr = 0 };
    if (cfg.custom_dns[0] != '\0' && config_validate_ipv4(cfg.custom_dns, NULL)) {
        upstream_dns.addr = ipaddr_addr(cfg.custom_dns);
    } else if (cfg.adblock_enabled && cfg.adblock_hybrid_adguard) {
        upstream_dns.addr = ipaddr_addr("94.140.14.14"); /* Hybrid AdGuard DNS */
    } else if (esp_netif_get_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &sta_dns) == ESP_OK &&
               sta_dns.ip.u_addr.ip4.addr != 0) {
        upstream_dns = sta_dns.ip.u_addr.ip4;
    } else {
        upstream_dns.addr = ipaddr_addr("8.8.8.8");
    }

    char up_dns_str[16];
    esp_ip4addr_ntoa(&upstream_dns, up_dns_str, sizeof(up_dns_str));
    dns_adblock_set_upstream_dns(up_dns_str);

    /* If Hybrid AdBlock proxy is enabled & running on UDP:53, point AP DHCP DNS to ESP32 LAN IP */
    esp_ip4_addr_t dns_to_offer = upstream_dns;
    if (cfg.adblock_enabled && dns_adblock_is_running()) {
        dns_to_offer.addr = ipaddr_addr(use_ip);
        system_monitor_log("info", "AP DHCP DNS -> %s (Local Hybrid AdBlock -> %s)", use_ip, up_dns_str);
    } else {
        system_monitor_log("info", "AP DHCP DNS -> %s (direct upstream)", up_dns_str);
    }

    configure_ap_netif_ip_and_dhcp(use_ip, use_mask, use_start, use_end, &dns_to_offer);

    /* Ensure default route points to upstream STA */
    esp_netif_set_default_netif(s_sta_netif);

    /* Enable NAPT on downstream AP netif (never double-enable) */
    if (!s_nat_active) {
        esp_err_t ret = esp_netif_napt_enable(s_ap_netif);
        if (ret == ESP_OK) {
            s_nat_active = true;
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_status.nat_enabled = true;
            s_status.subnet_auto_adjusted = adjusted;
            strlcpy(s_status.nat_state, "active", sizeof(s_status.nat_state));
            xSemaphoreGive(s_mutex);
            system_monitor_log("info", "IPv4 NAPT enabled on SoftAP (%s -> upstream)", use_ip);
            sync_portmap_rules(&cfg);
            app_core_set_state(APP_STATE_REPEATER_ONLINE, "Upstream connected and NAPT active");
        } else {
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_status.nat_enabled = false;
            strlcpy(s_status.nat_state, "error", sizeof(s_status.nat_state));
            xSemaphoreGive(s_mutex);
            system_monitor_log("error", "esp_netif_napt_enable failed: %s", esp_err_to_name(ret));
            app_core_set_state(APP_STATE_UPSTREAM_DEGRADED, "Failed to enable NAPT");
        }
    } else {
        app_core_set_state(APP_STATE_REPEATER_ONLINE, "Upstream reconnected with NAPT active");
    }

    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
}

/* Non-blocking Wi-Fi & IP Event Handler: NEVER calls vTaskDelay() */
static void wifi_ip_event_handler(void *arg, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_AP_STACONNECTED) {
            wifi_event_ap_staconnected_t *ev = (wifi_event_ap_staconnected_t *)event_data;
            ESP_LOGI(TAG, "AP STA joined: %02X:%02X:%02X:%02X:%02X:%02X AID=%u",
                     ev->mac[0], ev->mac[1], ev->mac[2], ev->mac[3], ev->mac[4], ev->mac[5], ev->aid);
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            for (int i = 0; i < WIFI_MGR_MAX_CLIENTS; i++) {
                if (!s_clients[i].active || memcmp(s_clients[i].mac, ev->mac, 6) == 0) {
                    s_clients[i].active = true;
                    memcpy(s_clients[i].mac, ev->mac, 6);
                    s_clients[i].aid = ev->aid;
                    s_clients[i].connect_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
                    break;
                }
            }
            uint8_t cnt = 0;
            for (int i = 0; i < WIFI_MGR_MAX_CLIENTS; i++) {
                if (s_clients[i].active) cnt++;
            }
            s_status.client_count = cnt;

            /* Track historical SoftAP clients & alert on brand-new MAC */
            char mac_str[18];
            snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                     ev->mac[0], ev->mac[1], ev->mac[2], ev->mac[3], ev->mac[4], ev->mac[5]);
            uint32_t now_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
            bool is_brand_new = true;
            for (size_t h = 0; h < s_client_hist_cnt; h++) {
                if (strcmp(s_client_hist[h].mac, mac_str) == 0) {
                    s_client_hist[h].last_seen_s = now_s;
                    s_client_hist[h].join_count++;
                    is_brand_new = false;
                    break;
                }
            }
            if (is_brand_new) {
                size_t idx = s_client_hist_cnt < WIFI_MGR_MAX_HISTORY ? s_client_hist_cnt++ : (WIFI_MGR_MAX_HISTORY - 1);
                strlcpy(s_client_hist[idx].mac, mac_str, sizeof(s_client_hist[idx].mac));
                s_client_hist[idx].first_seen_s = now_s;
                s_client_hist[idx].last_seen_s = now_s;
                s_client_hist[idx].join_count = 1;
                s_client_hist[idx].is_new_alert = true;
            }
            xSemaphoreGive(s_mutex);

            char payload[96];
            snprintf(payload, sizeof(payload), "{\"count\":%u}", (unsigned)cnt);
            app_core_emit_event("client", payload);
            if (is_brand_new) {
                snprintf(payload, sizeof(payload), "{\"message\":\"Thiet bi moi ket noi SoftAP: %s\"}", mac_str);
                app_core_emit_event("alert", payload);
                system_monitor_log("warn", "New device joined SoftAP: %s", mac_str);
            }

            wm_msg_t acl_msg = { .type = WM_MSG_CMD_CHECK_MAC_ACL };
            xQueueSend(s_queue, &acl_msg, 0);
        } else if (event_id == WIFI_EVENT_AP_STADISCONNECTED) {
            wifi_event_ap_stadisconnected_t *ev = (wifi_event_ap_stadisconnected_t *)event_data;
            ESP_LOGW(TAG, "AP STA left: %02X:%02X:%02X:%02X:%02X:%02X AID=%u reason=%u",
                     ev->mac[0], ev->mac[1], ev->mac[2], ev->mac[3], ev->mac[4], ev->mac[5], ev->aid, ev->reason);
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            for (int i = 0; i < WIFI_MGR_MAX_CLIENTS; i++) {
                if (s_clients[i].active && memcmp(s_clients[i].mac, ev->mac, 6) == 0) {
                    s_clients[i].active = false;
                }
            }
            uint8_t cnt = 0;
            for (int i = 0; i < WIFI_MGR_MAX_CLIENTS; i++) {
                if (s_clients[i].active) cnt++;
            }
            s_status.client_count = cnt;

            /* Track historical SoftAP clients & alert on brand-new MAC */
            char mac_str[18];
            snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                     ev->mac[0], ev->mac[1], ev->mac[2], ev->mac[3], ev->mac[4], ev->mac[5]);
            uint32_t now_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
            bool is_brand_new = true;
            for (size_t h = 0; h < s_client_hist_cnt; h++) {
                if (strcmp(s_client_hist[h].mac, mac_str) == 0) {
                    s_client_hist[h].last_seen_s = now_s;
                    s_client_hist[h].join_count++;
                    is_brand_new = false;
                    break;
                }
            }
            if (is_brand_new) {
                size_t idx = s_client_hist_cnt < WIFI_MGR_MAX_HISTORY ? s_client_hist_cnt++ : (WIFI_MGR_MAX_HISTORY - 1);
                strlcpy(s_client_hist[idx].mac, mac_str, sizeof(s_client_hist[idx].mac));
                s_client_hist[idx].first_seen_s = now_s;
                s_client_hist[idx].last_seen_s = now_s;
                s_client_hist[idx].join_count = 1;
                s_client_hist[idx].is_new_alert = true;
            }
            xSemaphoreGive(s_mutex);

            char payload[96];
            snprintf(payload, sizeof(payload), "{\"count\":%u}", (unsigned)cnt);
            app_core_emit_event("client", payload);
            if (is_brand_new) {
                snprintf(payload, sizeof(payload), "{\"message\":\"Thiet bi moi ket noi SoftAP: %s\"}", mac_str);
                app_core_emit_event("alert", payload);
                system_monitor_log("warn", "New device joined SoftAP: %s", mac_str);
            }
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            wifi_event_sta_disconnected_t *ev = (wifi_event_sta_disconnected_t *)event_data;
            wm_msg_t msg = { .type = WM_MSG_STA_DISCONNECTED, .reason = ev->reason };
            xQueueSend(s_queue, &msg, 0);
        } else if (event_id == WIFI_EVENT_SCAN_DONE) {
            wm_msg_t msg = { .type = WM_MSG_SCAN_DONE };
            xQueueSend(s_queue, &msg, 0);
        }
    } else if (event_base == IP_EVENT) {
        if (event_id == IP_EVENT_STA_GOT_IP) {
            wm_msg_t msg = { .type = WM_MSG_STA_GOT_IP };
            xQueueSend(s_queue, &msg, 0);
        } else if (event_id == IP_EVENT_STA_LOST_IP) {
            wm_msg_t msg = { .type = WM_MSG_STA_LOST_IP };
            xQueueSend(s_queue, &msg, 0);
        }
    }
}

static void handle_scan_done(void)
{
    uint16_t ap_num = WIFI_MGR_MAX_SCAN_RESULTS;
    wifi_ap_record_t *recs = calloc(WIFI_MGR_MAX_SCAN_RESULTS, sizeof(wifi_ap_record_t));
    if (!recs) {
        if (s_active_scan_job[0]) {
            app_job_update(s_active_scan_job, JOB_STATE_FAILED, 100, "Out of memory", NULL);
            s_active_scan_job[0] = '\0';
        }
        return;
    }

    esp_err_t ret = esp_wifi_scan_get_ap_records(&ap_num, recs);
    uint32_t dur_ms = (uint32_t)((esp_timer_get_time() - s_scan_start_us) / 1000LL);

    if (ret == ESP_OK) {
        cJSON *root = cJSON_CreateObject();
        cJSON_AddNumberToObject(root, "duration_ms", dur_ms);
        cJSON_AddNumberToObject(root, "count", ap_num);
        cJSON *arr = cJSON_AddArrayToObject(root, "networks");

        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_scan_count = ap_num;
        s_scan_ts_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
        s_scan_dur_ms = dur_ms;

        for (uint16_t i = 0; i < ap_num; i++) {
            strlcpy(s_scan_results[i].ssid, (const char *)recs[i].ssid, sizeof(s_scan_results[i].ssid));
            snprintf(s_scan_results[i].bssid, sizeof(s_scan_results[i].bssid),
                     "%02X:%02X:%02X:%02X:%02X:%02X",
                     recs[i].bssid[0], recs[i].bssid[1], recs[i].bssid[2],
                     recs[i].bssid[3], recs[i].bssid[4], recs[i].bssid[5]);
            s_scan_results[i].rssi = recs[i].rssi;
            s_scan_results[i].channel = recs[i].primary;
            strlcpy(s_scan_results[i].auth, auth_mode_str(recs[i].authmode), sizeof(s_scan_results[i].auth));

            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "ssid", s_scan_results[i].ssid);
            cJSON_AddStringToObject(item, "bssid", s_scan_results[i].bssid);
            cJSON_AddNumberToObject(item, "rssi", s_scan_results[i].rssi);
            cJSON_AddNumberToObject(item, "channel", s_scan_results[i].channel);
            cJSON_AddStringToObject(item, "auth", s_scan_results[i].auth);
            cJSON_AddItemToArray(arr, item);
        }
        xSemaphoreGive(s_mutex);

        char *json_str = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);

        if (s_active_scan_job[0]) {
            app_job_update(s_active_scan_job, JOB_STATE_DONE, 100, "Scan completed", json_str);
            s_active_scan_job[0] = '\0';
        }
        free(json_str);
        system_monitor_log("info", "Wi-Fi scan completed: %u APs in %lu ms", ap_num, (unsigned long)dur_ms);
    } else {
        if (s_active_scan_job[0]) {
            app_job_update(s_active_scan_job, JOB_STATE_FAILED, 100, "Wi-Fi scan failed", NULL);
            s_active_scan_job[0] = '\0';
        }
    }

    free(recs);

    if (s_nat_active) {
        app_core_set_state(APP_STATE_REPEATER_ONLINE, "Scan complete");
    } else if (s_sta_connected) {
        app_core_set_state(APP_STATE_UPSTREAM_CONNECTED, "Scan complete");
    } else {
        app_config_t cfg;
        config_store_get(&cfg);
        app_core_set_state(cfg.provisioned ? APP_STATE_AP_MANAGEMENT_READY : APP_STATE_UNPROVISIONED, "Scan complete");
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    }
}

static void rollback_pending_config(const char *err_msg)
{
    if (!s_apply_in_progress) {
        return;
    }
    app_core_set_state(APP_STATE_CONFIG_ROLLBACK, err_msg);
    system_monitor_log("warn", "Rolling back config: %s", err_msg);

    esp_wifi_disconnect();
    apply_ap_wifi_config(&s_backup_cfg);
    configure_ap_netif_ip_and_dhcp(s_backup_cfg.lan_ip, s_backup_cfg.lan_mask,
                                   s_backup_cfg.dhcp_start, s_backup_cfg.dhcp_end, NULL);
    if (s_backup_cfg.upstream_configured) {
        apply_sta_wifi_config_and_connect(&s_backup_cfg);
    } else {
        app_core_set_state(s_backup_cfg.provisioned ? APP_STATE_AP_MANAGEMENT_READY : APP_STATE_UNPROVISIONED,
                           "Rolled back to previous config");
    }

    app_job_update(s_apply_job_id, JOB_STATE_FAILED, 100, err_msg, NULL);
    s_apply_in_progress = false;
    s_apply_job_id[0] = '\0';
    mbedtls_platform_zeroize(&s_candidate_cfg, sizeof(s_candidate_cfg));
}

static void wifi_mgr_task(void *arg)
{
    wm_msg_t msg;
    int64_t last_rssi_sample_us = 0;
    int64_t last_sched_check_us = 0;

    while (1) {
        bool got_msg = (xQueueReceive(s_queue, &msg, pdMS_TO_TICKS(500)) == pdTRUE);
        int64_t now_us = esp_timer_get_time();

        /* NTP-based Repeater sleep schedule & daily maintenance reboot (every 30s) */
        if ((now_us - last_sched_check_us) >= 30000000LL) {
            last_sched_check_us = now_us;
            time_t epoch = 0;
            time(&epoch);
            if (epoch > 1700000000) {
                struct tm ti;
                localtime_r(&epoch, &ti);
                app_config_t *scfg = calloc(1, sizeof(app_config_t));
                if (scfg) {
                    config_store_get(scfg);
                    if (scfg->auto_reboot_enabled && ti.tm_hour == scfg->auto_reboot_hour &&
                        ti.tm_min == 0 && (now_us / 1000000LL) > 120) {
                        system_monitor_log("warn", "Scheduled daily reboot at %02d:00", ti.tm_hour);
                        mbedtls_platform_zeroize(scfg, sizeof(app_config_t));
                        free(scfg);
                        vTaskDelay(pdMS_TO_TICKS(1000));
                        esp_restart();
                    }
                    if (scfg->sched_enabled && scfg->sched_off_hour != scfg->sched_on_hour) {
                        bool in_sleep = false;
                        if (scfg->sched_off_hour < scfg->sched_on_hour) {
                            in_sleep = (ti.tm_hour >= scfg->sched_off_hour && ti.tm_hour < scfg->sched_on_hour);
                        } else {
                            in_sleep = (ti.tm_hour >= scfg->sched_off_hour || ti.tm_hour < scfg->sched_on_hour);
                        }
                        if (in_sleep && !s_sched_sleep_active) {
                            s_sched_sleep_active = true;
                            system_monitor_log("info", "Schedule: pausing Repeater for sleep window (%02d:00-%02d:00)",
                                               scfg->sched_off_hour, scfg->sched_on_hour);
                            wifi_manager_set_repeater_enabled(false);
                        } else if (!in_sleep && s_sched_sleep_active) {
                            s_sched_sleep_active = false;
                            system_monitor_log("info", "Schedule: resuming Repeater at %02d:00", scfg->sched_on_hour);
                            wifi_manager_set_repeater_enabled(true);
                        }
                    }
                    mbedtls_platform_zeroize(scfg, sizeof(app_config_t));
                    free(scfg);
                }
            }
        }

        /* Check transactional config apply timeout */
        if (s_apply_in_progress && now_us > s_apply_deadline_us) {
            rollback_pending_config("Het thoi gian ket noi Wi-Fi upstream; da rollback cau hinh cu");
        }

        /* Periodic RSSI & channel sampling when connected */
        if (s_sta_connected && (now_us - last_rssi_sample_us) >= 5000000LL) {
            last_rssi_sample_us = now_us;
            wifi_ap_record_t ap_info;
            if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                s_status.sta_rssi = ap_info.rssi;
                s_status.sta_channel = ap_info.primary;
                s_status.ap_channel = ap_info.primary;
                s_rssi_hist[s_rssi_head].uptime_s = (uint32_t)(now_us / 1000000ULL);
                s_rssi_hist[s_rssi_head].rssi = ap_info.rssi;
                s_rssi_head = (s_rssi_head + 1) % WIFI_MGR_RSSI_HISTORY_LEN;
                if (s_rssi_count < WIFI_MGR_RSSI_HISTORY_LEN) {
                    s_rssi_count++;
                }
                xSemaphoreGive(s_mutex);
            }
        }

        /* Reconnect backoff worker */
        if (!s_sta_connected && !s_sta_connecting && !s_apply_in_progress &&
            s_next_reconnect_us > 0 && now_us >= s_next_reconnect_us) {
            app_config_t cfg;
            config_store_get(&cfg);
            if (cfg.repeater_enabled && cfg.auto_reconnect && cfg.upstream_configured) {
                s_next_reconnect_us = 0;
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                s_status.reconnect_attempts++;
                uint32_t att = s_status.reconnect_attempts;
                xSemaphoreGive(s_mutex);

                /* Failover to backup profile every 3 failed attempts if configured */
                const char *target_ssid = cfg.upstream_ssid;
                const char *target_pass = cfg.upstream_pass;
                if (att > 0 && (att % 3) == 0) {
                    for (int step = 0; step < CONFIG_MAX_PROFILES + 1; step++) {
                        s_active_profile_idx++;
                        if (s_active_profile_idx >= CONFIG_MAX_PROFILES) {
                            s_active_profile_idx = -1;
                            break;
                        }
                        if (cfg.backup_profiles[s_active_profile_idx].in_use &&
                            cfg.backup_profiles[s_active_profile_idx].ssid[0] != '\0') {
                            break;
                        }
                    }
                }
                if (s_active_profile_idx >= 0 && s_active_profile_idx < CONFIG_MAX_PROFILES &&
                    cfg.backup_profiles[s_active_profile_idx].in_use) {
                    target_ssid = cfg.backup_profiles[s_active_profile_idx].ssid;
                    target_pass = cfg.backup_profiles[s_active_profile_idx].pass;
                    system_monitor_log("warn", "Failover to backup Wi-Fi profile '%s' (attempt %lu)",
                                       target_ssid, (unsigned long)att);
                } else {
                    system_monitor_log("info", "Reconnecting to upstream '%s' (attempt %lu)",
                                       target_ssid, (unsigned long)att);
                }
                apply_sta_creds_and_connect(target_ssid, target_pass);
            } else {
                s_next_reconnect_us = 0;
            }
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
        }

        if (!got_msg) {
            continue;
        }

        switch (msg.type) {
        case WM_MSG_STA_GOT_IP: {
            s_sta_connecting = false;
            s_sta_connected = true;
            s_backoff_ms = 2000;
            s_next_reconnect_us = 0;
            s_auth_fail_count = 0;

            esp_netif_ip_info_t ip_info;
            esp_netif_get_ip_info(s_sta_netif, &ip_info);
            esp_netif_dns_info_t dns_info;
            memset(&dns_info, 0, sizeof(dns_info));
            esp_netif_get_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &dns_info);

            wifi_ap_record_t ap_info;
            memset(&ap_info, 0, sizeof(ap_info));
            esp_wifi_sta_get_ap_info(&ap_info);

            xSemaphoreTake(s_mutex, portMAX_DELAY);
            strlcpy(s_status.sta_state, "connected", sizeof(s_status.sta_state));
            s_status.sta_rssi = ap_info.rssi;
            s_status.sta_channel = ap_info.primary;
            s_status.ap_channel = ap_info.primary;
            s_status.reconnect_attempts = 0;
            s_status.sta_last_error[0] = '\0';
            esp_ip4addr_ntoa(&ip_info.ip, s_status.sta_ip, sizeof(s_status.sta_ip));
            esp_ip4addr_ntoa(&ip_info.netmask, s_status.sta_mask, sizeof(s_status.sta_mask));
            esp_ip4addr_ntoa(&ip_info.gw, s_status.sta_gateway, sizeof(s_status.sta_gateway));
            if (dns_info.ip.u_addr.ip4.addr != 0) {
                esp_ip4addr_ntoa(&dns_info.ip.u_addr.ip4, s_status.sta_dns, sizeof(s_status.sta_dns));
            } else {
                strlcpy(s_status.sta_dns, "8.8.8.8", sizeof(s_status.sta_dns));
            }
            xSemaphoreGive(s_mutex);

            system_monitor_log("info", "STA got IP %s gw %s ch %u rssi %d",
                               s_status.sta_ip, s_status.sta_gateway,
                               (unsigned)ap_info.primary, (int)ap_info.rssi);

            system_monitor_start_sntp();
            app_core_set_state(APP_STATE_UPSTREAM_CONNECTED, "STA obtained IPv4");

            /* If transactional config apply was waiting for upstream connect, commit now! */
            if (s_apply_in_progress) {
                app_job_update(s_apply_job_id, JOB_STATE_RUNNING, 75, "Upstream ket noi thanh cong, dang luu NVS va bat NAT...", NULL);
                apply_ap_wifi_config(&s_candidate_cfg);
                esp_err_t save_ret = config_store_save(&s_candidate_cfg);
                enable_nat_for_upstream();
                if (save_ret == ESP_OK) {
                    app_job_update(s_apply_job_id, JOB_STATE_DONE, 100, "Da ap dung va luu cau hinh thanh cong", NULL);
                } else {
                    app_job_update(s_apply_job_id, JOB_STATE_FAILED, 100, "Ket noi duoc nhung luu NVS that bai", NULL);
                }
                s_apply_in_progress = false;
                s_apply_job_id[0] = '\0';
                mbedtls_platform_zeroize(&s_candidate_cfg, sizeof(s_candidate_cfg));
                mbedtls_platform_zeroize(&s_backup_cfg, sizeof(s_backup_cfg));
            } else {
                enable_nat_for_upstream();
            }
            break;
        }

        case WM_MSG_STA_DISCONNECTED: {
            s_sta_connecting = false;
            s_sta_connected = false;
            disable_nat_if_active();

            const char *reason_txt = disconnect_reason_str(msg.reason);
            if (is_auth_failure_reason(msg.reason)) {
                s_auth_fail_count++;
            }

            xSemaphoreTake(s_mutex, portMAX_DELAY);
            strlcpy(s_status.sta_state, "disconnected", sizeof(s_status.sta_state));
            s_status.sta_ip[0] = '\0';
            s_status.sta_gateway[0] = '\0';
            s_status.sta_rssi = 0;
            strlcpy(s_status.sta_last_error, reason_txt, sizeof(s_status.sta_last_error));
            xSemaphoreGive(s_mutex);

            system_monitor_log("warn", "STA disconnected (reason=%u): %s", (unsigned)msg.reason, reason_txt);

            if (s_apply_in_progress) {
                if (is_auth_failure_reason(msg.reason) || msg.reason == WIFI_REASON_NO_AP_FOUND) {
                    rollback_pending_config(reason_txt);
                } else {
                    /* Retry once inside the apply window */
                    esp_wifi_connect();
                    s_sta_connecting = true;
                }
                break;
            }

            app_config_t cfg;
            config_store_get(&cfg);
            if (cfg.repeater_enabled && cfg.auto_reconnect && cfg.upstream_configured) {
                uint32_t jitter = esp_random() % 1000;
                uint32_t delay_ms = s_backoff_ms + jitter;
                s_next_reconnect_us = esp_timer_get_time() + ((int64_t)delay_ms * 1000LL);
                s_backoff_ms = (s_backoff_ms * 2 > 30000) ? 30000 : (s_backoff_ms * 2);
                app_core_set_state(APP_STATE_RECONNECTING, reason_txt);
            } else {
                app_core_set_state(APP_STATE_AP_MANAGEMENT_READY, reason_txt);
            }
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            break;
        }

        case WM_MSG_STA_LOST_IP: {
            s_sta_connected = false;
            disable_nat_if_active();
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_status.sta_ip[0] = '\0';
            s_status.sta_gateway[0] = '\0';
            strlcpy(s_status.sta_state, "disconnected", sizeof(s_status.sta_state));
            xSemaphoreGive(s_mutex);
            app_core_set_state(APP_STATE_UPSTREAM_DEGRADED, "STA lost IPv4 lease");
            break;
        }

        case WM_MSG_CMD_SCAN: {
            strlcpy(s_active_scan_job, msg.job_id, sizeof(s_active_scan_job));
            app_job_update(s_active_scan_job, JOB_STATE_RUNNING, 25, "Dang quet mang Wi-Fi 2.4 GHz...", NULL);
            app_core_set_state(APP_STATE_SCANNING, "User requested Wi-Fi scan");

            wifi_scan_config_t sc = {
                .ssid = NULL,
                .bssid = NULL,
                .channel = 0,
                .show_hidden = true,
                .scan_type = WIFI_SCAN_TYPE_ACTIVE
            };
            s_scan_start_us = esp_timer_get_time();
            esp_err_t ret = esp_wifi_scan_start(&sc, false);
            if (ret != ESP_OK) {
                app_job_update(s_active_scan_job, JOB_STATE_FAILED, 100, "Khong the bat dau quet Wi-Fi", NULL);
                s_active_scan_job[0] = '\0';
            }
            break;
        }

        case WM_MSG_SCAN_DONE: {
            handle_scan_done();
            break;
        }

        case WM_MSG_CMD_CONNECT: {
            app_config_t cfg;
            config_store_get(&cfg);
            if (!cfg.upstream_configured) {
                app_job_update(msg.job_id, JOB_STATE_FAILED, 100, "Chua cau hinh Wi-Fi upstream", NULL);
            } else {
                esp_wifi_disconnect();
                esp_err_t ret = apply_sta_wifi_config_and_connect(&cfg);
                if (ret == ESP_OK) {
                    app_job_update(msg.job_id, JOB_STATE_DONE, 100, "Da gui lenh ket noi upstream", NULL);
                } else {
                    app_job_update(msg.job_id, JOB_STATE_FAILED, 100, "Loi khi bat dau ket noi upstream", NULL);
                }
            }
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            break;
        }

        case WM_MSG_CMD_APPLY_CONFIG: {
            if (!msg.pending_cfg) {
                app_job_update(msg.job_id, JOB_STATE_FAILED, 100, "Thieu du lieu cau hinh", NULL);
                break;
            }
            config_store_get(&s_backup_cfg);
            s_candidate_cfg = *msg.pending_cfg;
            mbedtls_platform_zeroize(msg.pending_cfg, sizeof(app_config_t));
            free(msg.pending_cfg);
            msg.pending_cfg = NULL;
            strlcpy(s_apply_job_id, msg.job_id, sizeof(s_apply_job_id));

            if (msg.test_upstream && s_candidate_cfg.upstream_configured) {
                s_apply_in_progress = true;
                s_apply_deadline_us = esp_timer_get_time() + 18000000LL; /* 18s timeout */
                app_job_update(s_apply_job_id, JOB_STATE_RUNNING, 30, "Dang kiem thu ket noi Wi-Fi upstream...", NULL);
                disable_nat_if_active();
                esp_wifi_disconnect();
                esp_err_t ret = apply_sta_wifi_config_and_connect(&s_candidate_cfg);
                if (ret != ESP_OK) {
                    rollback_pending_config("Khong the ap dung cau hinh STA");
                }
            } else {
                /* AP/LAN only update — apply immediately while preserving management AP */
                app_job_update(s_apply_job_id, JOB_STATE_RUNNING, 50, "Dang ap dung cau hinh SoftAP/LAN...", NULL);
                esp_err_t r1 = apply_ap_wifi_config(&s_candidate_cfg);
                esp_err_t r2 = configure_ap_netif_ip_and_dhcp(
                    s_candidate_cfg.lan_ip, s_candidate_cfg.lan_mask,
                    s_candidate_cfg.dhcp_start, s_candidate_cfg.dhcp_end, NULL);
                if (r1 == ESP_OK && r2 == ESP_OK && config_store_save(&s_candidate_cfg) == ESP_OK) {
                    if (s_sta_connected) {
                        enable_nat_for_upstream();
                    }
                    app_job_update(s_apply_job_id, JOB_STATE_DONE, 100, "Da cap nhat cau hinh thanh cong", NULL);
                } else {
                    app_job_update(s_apply_job_id, JOB_STATE_FAILED, 100, "Loi khi ap dung cau hinh AP/LAN", NULL);
                }
                s_apply_job_id[0] = '\0';
                mbedtls_platform_zeroize(&s_candidate_cfg, sizeof(s_candidate_cfg));
                mbedtls_platform_zeroize(&s_backup_cfg, sizeof(s_backup_cfg));
            }
            break;
        }

        case WM_MSG_CMD_SET_REPEATER: {
            bool en = msg.test_upstream;
            app_config_t cfg;
            config_store_get(&cfg);
            cfg.repeater_enabled = en;
            config_store_save(&cfg);
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_status.repeater_enabled = en;
            xSemaphoreGive(s_mutex);

            if (!en) {
                s_next_reconnect_us = 0;
                s_sta_connecting = false;
                s_sta_connected = false;
                disable_nat_if_active();
                esp_wifi_disconnect();
                configure_ap_netif_ip_and_dhcp(cfg.lan_ip, cfg.lan_mask, cfg.dhcp_start, cfg.dhcp_end, NULL);
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                strlcpy(s_status.sta_state, "disconnected", sizeof(s_status.sta_state));
                s_status.sta_ip[0] = '\0';
                s_status.sta_gateway[0] = '\0';
                s_status.sta_rssi = 0;
                xSemaphoreGive(s_mutex);
                app_core_set_state(APP_STATE_AP_MANAGEMENT_READY, "Repeater da tat (chi giu SoftAP quan tri)");
                system_monitor_log("info", "Repeater disabled by user; management SoftAP preserved");
            } else {
                system_monitor_log("info", "Repeater enabled by user");
                if (cfg.upstream_configured) {
                    apply_sta_wifi_config_and_connect(&cfg);
                } else {
                    app_core_set_state(APP_STATE_AP_MANAGEMENT_READY, "Repeater da bat (chua cau hinh upstream)");
                }
            }
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            break;
        }

        case WM_MSG_CMD_CHECK_MAC_ACL: {
            enforce_softap_mac_acl_now();
            break;
        }

        case WM_MSG_CMD_APPLY_PRO: {
            app_config_t cfg;
            config_store_get(&cfg);
            apply_rf_settings(&cfg);
            if (s_sta_connected && s_nat_active) {
                enable_nat_for_upstream();
                sync_portmap_rules(&cfg);
            }
            system_monitor_log("info", "Pro RF/DNS/Portmap settings applied (TX=%udBm, PS=%s)",
                               (unsigned)cfg.wifi_tx_power_dbm, cfg.wifi_ps_disabled ? "NONE" : "MIN_MODEM");
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            break;
        }

        case WM_MSG_CMD_RESTART: {
            system_monitor_log("info", "Restarting Wi-Fi service...");
            disable_nat_if_active();
            esp_wifi_disconnect();
            app_config_t cfg;
            config_store_get(&cfg);
            apply_ap_wifi_config(&cfg);
            if (cfg.upstream_configured) {
                apply_sta_wifi_config_and_connect(&cfg);
            }
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            break;
        }

        default:
            break;
        }
    }
}

esp_err_t wifi_manager_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    s_queue = xQueueCreate(16, sizeof(wm_msg_t));
    if (!s_mutex || !s_queue) {
        return ESP_ERR_NO_MEM;
    }

    memset(&s_status, 0, sizeof(s_status));
    strlcpy(s_status.sta_state, "disconnected", sizeof(s_status.sta_state));
    strlcpy(s_status.nat_state, "inactive", sizeof(s_status.nat_state));
    memset(s_clients, 0, sizeof(s_clients));

    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t ev_ret = esp_event_loop_create_default();
    if (ev_ret != ESP_OK && ev_ret != ESP_ERR_INVALID_STATE) {
        return ev_ret;
    }

    s_ap_netif = esp_netif_create_default_wifi_ap();
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (!s_ap_netif || !s_sta_netif) {
        return ESP_FAIL;
    }

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_ip_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_ip_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, &wifi_ip_event_handler, NULL));

    app_config_t *cfg = calloc(1, sizeof(app_config_t));
    if (!cfg) return ESP_ERR_NO_MEM;
    config_store_get(cfg);

    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(apply_ap_wifi_config(cfg));
    ESP_ERROR_CHECK(configure_ap_netif_ip_and_dhcp(cfg->lan_ip, cfg->lan_mask, cfg->dhcp_start, cfg->dhcp_end, NULL));
    ESP_ERROR_CHECK(esp_wifi_start());
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.wifi_tx_power_dbm = cfg->wifi_tx_power_dbm;
    s_status.wifi_ps_disabled = cfg->wifi_ps_disabled;
    xSemaphoreGive(s_mutex);

    xTaskCreate(wifi_mgr_task, "wifi_mgr_task", 8192, NULL, 5, NULL);

    if (!cfg->provisioned) {
        app_core_set_state(APP_STATE_UNPROVISIONED, "First boot — awaiting web setup");
    } else {
        app_core_set_state(APP_STATE_AP_MANAGEMENT_READY, "Management SoftAP ready");
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.repeater_enabled = cfg->repeater_enabled;
    xSemaphoreGive(s_mutex);

    if (cfg->repeater_enabled && cfg->upstream_configured) {
        apply_sta_wifi_config_and_connect(cfg);
    }

    system_monitor_log("info", "Wi-Fi APSTA started: SoftAP='%s' IP=%s", cfg->ap_ssid, cfg->lan_ip);
    mbedtls_platform_zeroize(cfg, sizeof(app_config_t));
    free(cfg);
    return ESP_OK;
}

void wifi_manager_get_status(wifi_runtime_status_t *out_status)
{
    if (!out_status || !s_mutex) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out_status = s_status;
    xSemaphoreGive(s_mutex);
}

bool wifi_manager_is_ip_in_ap_subnet(uint32_t peer_ip_net_order)
{
    if (!s_mutex) {
        return false;
    }
    uint32_t peer_host = ntohl(peer_ip_net_order);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    uint32_t lan_ip = s_active_lan_ip_host;
    uint32_t lan_mask = s_active_lan_mask_host;
    xSemaphoreGive(s_mutex);
    if (lan_mask == 0) {
        return false;
    }
    return (peer_host & lan_mask) == (lan_ip & lan_mask);
}

esp_err_t wifi_manager_start_scan(const char *job_id)
{
    if (!s_queue || !job_id) return ESP_ERR_INVALID_STATE;
    wm_msg_t msg = { .type = WM_MSG_CMD_SCAN };
    strlcpy(msg.job_id, job_id, sizeof(msg.job_id));
    return (xQueueSend(s_queue, &msg, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t wifi_manager_start_apply_config(const char *job_id, const app_config_t *new_cfg, bool test_upstream)
{
    if (!s_queue || !job_id || !new_cfg) return ESP_ERR_INVALID_ARG;
    app_config_t *copy = malloc(sizeof(app_config_t));
    if (!copy) return ESP_ERR_NO_MEM;
    *copy = *new_cfg;
    wm_msg_t msg = { .type = WM_MSG_CMD_APPLY_CONFIG, .pending_cfg = copy, .test_upstream = test_upstream };
    strlcpy(msg.job_id, job_id, sizeof(msg.job_id));
    if (xQueueSend(s_queue, &msg, pdMS_TO_TICKS(100)) != pdTRUE) {
        mbedtls_platform_zeroize(copy, sizeof(app_config_t));
        free(copy);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t wifi_manager_start_connect(const char *job_id)
{
    if (!s_queue || !job_id) return ESP_ERR_INVALID_STATE;
    wm_msg_t msg = { .type = WM_MSG_CMD_CONNECT };
    strlcpy(msg.job_id, job_id, sizeof(msg.job_id));
    return (xQueueSend(s_queue, &msg, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t wifi_manager_set_repeater_enabled(bool enabled)
{
    if (!s_queue) return ESP_ERR_INVALID_STATE;
    wm_msg_t msg = { .type = WM_MSG_CMD_SET_REPEATER, .test_upstream = enabled };
    return (xQueueSend(s_queue, &msg, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t wifi_manager_enforce_mac_acl(void)
{
    if (!s_queue) return ESP_ERR_INVALID_STATE;
    wm_msg_t msg = { .type = WM_MSG_CMD_CHECK_MAC_ACL };
    return (xQueueSend(s_queue, &msg, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t wifi_manager_apply_pro_settings(void)
{
    if (!s_queue) return ESP_ERR_INVALID_STATE;
    wm_msg_t msg = { .type = WM_MSG_CMD_APPLY_PRO };
    return (xQueueSend(s_queue, &msg, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t wifi_manager_restart_service(void)
{
    if (!s_queue) return ESP_ERR_INVALID_STATE;
    wm_msg_t msg = { .type = WM_MSG_CMD_RESTART };
    return (xQueueSend(s_queue, &msg, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

size_t wifi_manager_get_clients(wifi_client_info_t *out_clients, size_t max_clients)
{
    if (!out_clients || max_clients == 0 || !s_mutex) {
        return 0;
    }

    wifi_sta_list_t sta_list;
    memset(&sta_list, 0, sizeof(sta_list));
    if (esp_wifi_ap_get_sta_list(&sta_list) != ESP_OK) {
        return 0;
    }

    size_t count = sta_list.num;
    if (count > max_clients) count = max_clients;
    if (count > WIFI_MGR_MAX_CLIENTS) count = WIFI_MGR_MAX_CLIENTS;

    esp_netif_pair_mac_ip_t pairs[WIFI_MGR_MAX_CLIENTS];
    memset(pairs, 0, sizeof(pairs));
    for (size_t i = 0; i < count; i++) {
        memcpy(pairs[i].mac, sta_list.sta[i].mac, 6);
    }
    if (count > 0 && s_ap_netif) {
        esp_netif_dhcps_get_clients_by_mac(s_ap_netif, (int)count, pairs);
    }

    uint32_t now_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (size_t i = 0; i < count; i++) {
        memset(&out_clients[i], 0, sizeof(wifi_client_info_t));
        snprintf(out_clients[i].mac, sizeof(out_clients[i].mac),
                 "%02X:%02X:%02X:%02X:%02X:%02X",
                 sta_list.sta[i].mac[0], sta_list.sta[i].mac[1], sta_list.sta[i].mac[2],
                 sta_list.sta[i].mac[3], sta_list.sta[i].mac[4], sta_list.sta[i].mac[5]);

        /* Match tracked client for AID and connect timestamp */
        for (int j = 0; j < WIFI_MGR_MAX_CLIENTS; j++) {
            if (s_clients[j].active && memcmp(s_clients[j].mac, sta_list.sta[i].mac, 6) == 0) {
                out_clients[i].aid = s_clients[j].aid;
                out_clients[i].connected_seconds = (now_s >= s_clients[j].connect_s) ? (now_s - s_clients[j].connect_s) : 0;
                break;
            }
        }

        if (pairs[i].ip.addr != 0) {
            out_clients[i].has_ip = true;
            esp_ip4addr_ntoa(&pairs[i].ip, out_clients[i].ip, sizeof(out_clients[i].ip));
        } else {
            out_clients[i].has_ip = false;
        }
    }
    xSemaphoreGive(s_mutex);
    return count;
}

size_t wifi_manager_get_client_history(wifi_client_history_t *out_hist, size_t max_hist)
{
    if (!s_mutex || !out_hist || max_hist == 0) return 0;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    size_t n = s_client_hist_cnt < max_hist ? s_client_hist_cnt : max_hist;
    for (size_t i = 0; i < n; i++) {
        out_hist[i] = s_client_hist[i];
    }
    xSemaphoreGive(s_mutex);
    return n;
}

void wifi_manager_ack_client_alerts(void)
{
    if (!s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (size_t i = 0; i < s_client_hist_cnt; i++) {
        s_client_hist[i].is_new_alert = false;
    }
    xSemaphoreGive(s_mutex);
}

size_t wifi_manager_get_last_scan(wifi_scan_item_t *out_items, size_t max_items,
                                  uint32_t *out_timestamp_s, uint32_t *out_duration_ms)
{
    if (!s_mutex) return 0;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    size_t n = s_scan_count < max_items ? s_scan_count : max_items;
    if (out_items && n > 0) {
        memcpy(out_items, s_scan_results, n * sizeof(wifi_scan_item_t));
    }
    if (out_timestamp_s) *out_timestamp_s = s_scan_ts_s;
    if (out_duration_ms) *out_duration_ms = s_scan_dur_ms;
    xSemaphoreGive(s_mutex);
    return n;
}

size_t wifi_manager_get_rssi_history(rssi_sample_t *out_samples, size_t max_samples)
{
    if (!s_mutex || !out_samples || max_samples == 0) return 0;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    size_t n = s_rssi_count < max_samples ? s_rssi_count : max_samples;
    size_t start = (s_rssi_head + WIFI_MGR_RSSI_HISTORY_LEN - n) % WIFI_MGR_RSSI_HISTORY_LEN;
    for (size_t i = 0; i < n; i++) {
        out_samples[i] = s_rssi_hist[(start + i) % WIFI_MGR_RSSI_HISTORY_LEN];
    }
    xSemaphoreGive(s_mutex);
    return n;
}
