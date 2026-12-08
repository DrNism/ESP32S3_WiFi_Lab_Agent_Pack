idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES app_update mdns config_store system_monitor app_core wifi_manager auth_manager diagnostics dns_adblock web_server
)
