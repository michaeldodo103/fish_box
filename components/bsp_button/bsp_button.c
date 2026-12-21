#include "bsp_button.h"

#include "bsp_pins.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "bsp_button";

#define BTN_DEBOUNCE_MS 25
#define BTN_LONG_MS     1200

static bool s_ready;
static bool s_last_raw; /* 最近一次读数（true=按下） */
static bool s_stable;   /* 消抖后的稳定状态 */
static int64_t s_raw_change_ms;
static int64_t s_down_ms;
static bool s_long_fired;
static uint32_t s_short_n;
static uint32_t s_long_n;

esp_err_t bsp_button_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_BUTTON_BOOT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "gpio_config failed: %s", esp_err_to_name(err));
        return err;
    }
    s_last_raw = (gpio_get_level(PIN_BUTTON_BOOT) == 0);
    s_stable = s_last_raw;
    s_raw_change_ms = esp_timer_get_time() / 1000;
    s_down_ms = 0;
    s_long_fired = s_last_raw; /* 开机时已按住不算一次短/长按 */
    s_short_n = 0;
    s_long_n = 0;
    s_ready = true;
    ESP_LOGI(TAG, "BOOT button ready on IO%d (active low)", PIN_BUTTON_BOOT);
    return ESP_OK;
}

bool bsp_button_is_ready(void)
{
    return s_ready;
}

int bsp_button_level(void)
{
    return s_ready ? gpio_get_level(PIN_BUTTON_BOOT) : 1;
}

void bsp_button_counters(uint32_t *short_n, uint32_t *long_n)
{
    if (short_n) {
        *short_n = s_short_n;
    }
    if (long_n) {
        *long_n = s_long_n;
    }
}

bsp_btn_event_t bsp_button_poll(void)
{
    if (!s_ready) {
        return BSP_BTN_NONE;
    }
    int64_t now = esp_timer_get_time() / 1000;
    bool pressed = (gpio_get_level(PIN_BUTTON_BOOT) == 0);

    if (pressed != s_last_raw) {
        s_last_raw = pressed;
        s_raw_change_ms = now;
    }
    if (s_last_raw != s_stable && now - s_raw_change_ms >= BTN_DEBOUNCE_MS) {
        s_stable = s_last_raw;
        if (s_stable) {
            s_down_ms = now;
            s_long_fired = false;
        } else if (!s_long_fired) {
            s_short_n++;
            return BSP_BTN_SHORT;
        }
    }
    if (s_stable && !s_long_fired && now - s_down_ms >= BTN_LONG_MS) {
        s_long_fired = true;
        s_long_n++;
        return BSP_BTN_LONG;
    }
    return BSP_BTN_NONE;
}
