idf_component_register(
    SRCS "system_monitor.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_system esp_psram spi_flash esp_timer lwip app_update esp_driver_tsens
)
