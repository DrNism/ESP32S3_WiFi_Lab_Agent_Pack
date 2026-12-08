idf_component_register(
    SRCS "config_store.c"
    INCLUDE_DIRS "include"
    REQUIRES nvs_flash esp_wifi esp_netif lwip mbedtls
)
