#include "esp_log.h"
#include "esp_ota_ops.h"
#include "mdns.h"
#include "config_store.h"
#include "system_monitor.h"
#include "app_core.h"
#include "wifi_manager.h"
#include "auth_manager.h"
#include "diagnostics.h"
#include "dns_adblock.h"
#include "web_server.h"

static const char *TAG = "app_main";

void app_main(void)
{
    ESP_LOGI(TAG, "Starting ESP32-S3 WiFi Lab v%s", FIRMWARE_VERSION_STR);
    ESP_ERROR_CHECK(system_monitor_init());
    ESP_ERROR_CHECK(config_store_init());
    ESP_ERROR_CHECK(app_core_init());
    ESP_ERROR_CHECK(auth_manager_init());
    ESP_ERROR_CHECK(wifi_manager_init());
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("wifilab");
        mdns_instance_name_set("ESP32-S3 WiFi Lab");
        mdns_service_add("ESP32-S3 WiFi Lab", "_http", "_tcp", 80, NULL, 0);
        system_monitor_log("info", "Official mDNS started: http://wifilab.local/");
    }
    ESP_ERROR_CHECK(dns_adblock_init());
    ESP_ERROR_CHECK(diagnostics_init());
    ESP_ERROR_CHECK(web_server_start());

    /* Mark OTA image valid after all critical services initialized cleanly */
    esp_ota_mark_app_valid_cancel_rollback();
}
