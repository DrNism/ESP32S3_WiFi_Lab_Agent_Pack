idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES config_store system_monitor app_core wifi_manager auth_manager diagnostics web_server
)
