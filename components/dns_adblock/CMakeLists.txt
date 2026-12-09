idf_component_register(
    SRCS "dns_adblock.c"
    INCLUDE_DIRS "include"
    REQUIRES lwip esp_timer esp_psram esp_http_client esp-tls mbedtls spiffs config_store app_core system_monitor
)
