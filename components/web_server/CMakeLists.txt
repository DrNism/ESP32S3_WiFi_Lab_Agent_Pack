idf_component_register(
    SRCS "web_server.c"
    INCLUDE_DIRS "include"
    EMBED_TXTFILES
        "../../web/index.html"
        "../../web/app.css"
        "../../web/app.js"
    REQUIRES esp_http_server app_update lwip json mbedtls esp_timer config_store app_core wifi_manager auth_manager diagnostics dns_adblock system_monitor
)
