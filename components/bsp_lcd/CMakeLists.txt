idf_component_register(SRCS "bsp_lcd.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES bsp_pins esp_driver_spi esp_driver_gpio esp_timer)
