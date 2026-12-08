idf_component_register(
    SRCS "wifi_manager.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_netif esp_event lwip esp_timer json mbedtls config_store app_core system_monitor dns_adblock
)
