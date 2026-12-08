idf_component_register(
    SRCS "auth_manager.c"
    INCLUDE_DIRS "include"
    REQUIRES config_store system_monitor mbedtls esp_timer esp_system
)
