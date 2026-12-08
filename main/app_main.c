#include "esp_log.h"
#include "config_store.h"
#include "system_monitor.h"
#include "app_core.h"
#include "wifi_manager.h"
#include "auth_manager.h"
#include "diagnostics.h"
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
    ESP_ERROR_CHECK(diagnostics_init());
    ESP_ERROR_CHECK(web_server_start());
}
