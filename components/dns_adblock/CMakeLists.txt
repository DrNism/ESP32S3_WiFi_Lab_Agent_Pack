idf_component_register(
    SRCS "dns_adblock.c"
    INCLUDE_DIRS "include"
    REQUIRES lwip esp_timer esp_psram mbedtls config_store system_monitor
)
