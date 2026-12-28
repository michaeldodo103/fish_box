idf_component_register(SRCS "tank_scene.c" "theme_tropical.c" "theme_chinese.c" "theme_caribbean.c"
                            "theme_japanese.c" "theme_arctic.c" "fish.c" "hud_font.c" "clock_face.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES bsp_lcd tank_render tank_assets esp_timer nvs_flash)
