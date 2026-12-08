#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "config_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_MGR_MAX_SCAN_RESULTS 32
#define WIFI_MGR_MAX_CLIENTS      8
#define WIFI_MGR_MAX_HISTORY      16
#define WIFI_MGR_RSSI_HISTORY_LEN 60

typedef struct {
    char mac[18];
    uint32_t first_seen_s;
    uint32_t last_seen_s;
    uint32_t join_count;
    bool is_new_alert;
} wifi_client_history_t;

typedef struct {
    char ssid[33];
    char bssid[18];
    int8_t rssi;
    uint8_t channel;
    char auth[20];
} wifi_scan_item_t;

typedef struct {
    char mac[18];
    uint16_t aid;
    bool has_ip;
    char ip[16];
    uint32_t connected_seconds;
} wifi_client_info_t;

typedef struct {
    /* Upstream STA */
    char sta_state[24]; /* disconnected, connecting, connected, failed */
    char sta_ssid[33];
    int8_t sta_rssi;
    uint8_t sta_channel;
    char sta_ip[16];
    char sta_mask[16];
    char sta_gateway[16];
    char sta_dns[16];
    char sta_last_error[96];
    uint32_t reconnect_attempts;

    /* Downstream AP */
    bool ap_enabled;
    char ap_ssid[33];
    uint8_t ap_channel;
    char lan_ip[16];
    char lan_mask[16];
    char dhcp_start[16];
    char dhcp_end[16];
    char ap_dns[16];
    bool subnet_auto_adjusted;
    uint8_t client_count;

    /* NAT / Repeater / RF */
    bool repeater_enabled;
    bool nat_enabled;
    char nat_state[24]; /* inactive, starting, active, error */
    uint8_t wifi_tx_power_dbm;
    bool wifi_ps_disabled;
} wifi_runtime_status_t;

typedef struct {
    uint32_t uptime_s;
    int8_t rssi;
} rssi_sample_t;

esp_err_t wifi_manager_init(void);
void wifi_manager_get_status(wifi_runtime_status_t *out_status);
bool wifi_manager_is_ip_in_ap_subnet(uint32_t peer_ip_net_order);

/* Async operations (return ESP_OK after enqueuing job) */
esp_err_t wifi_manager_start_scan(const char *job_id);
esp_err_t wifi_manager_start_apply_config(const char *job_id, const app_config_t *new_cfg, bool test_upstream);
esp_err_t wifi_manager_start_connect(const char *job_id);
esp_err_t wifi_manager_set_repeater_enabled(bool enabled);
esp_err_t wifi_manager_enforce_mac_acl(void);
esp_err_t wifi_manager_apply_pro_settings(void);
esp_err_t wifi_manager_restart_service(void);

/* Monitoring data */
size_t wifi_manager_get_clients(wifi_client_info_t *out_clients, size_t max_clients);
size_t wifi_manager_get_client_history(wifi_client_history_t *out_hist, size_t max_hist);
void wifi_manager_ack_client_alerts(void);
size_t wifi_manager_get_last_scan(wifi_scan_item_t *out_items, size_t max_items,
                                  uint32_t *out_timestamp_s, uint32_t *out_duration_ms);
size_t wifi_manager_get_rssi_history(rssi_sample_t *out_samples, size_t max_samples);

#ifdef __cplusplus
}
#endif
