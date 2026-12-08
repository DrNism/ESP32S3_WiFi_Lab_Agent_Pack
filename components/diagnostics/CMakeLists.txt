idf_component_register(
    SRCS "diagnostics.c"
    INCLUDE_DIRS "include"
    REQUIRES lwip esp_http_client esp-tls mbedtls json esp_timer app_core wifi_manager system_monitor
)
