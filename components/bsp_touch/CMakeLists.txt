idf_component_register(SRCS "bsp_touch.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES bsp_pins esp_driver_i2c esp_driver_gpio)
