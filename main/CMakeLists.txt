idf_component_register(SRCS "main.c" "gesture.c" "cmd_console.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES console nvs_flash spi_flash esp_timer esp_driver_gpio bsp_pins bsp_lcd bsp_touch bsp_button tank_render tank_scene tank_assets)
