#include "bsp_touch.h"

#include <string.h>

#include "bsp_pins.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static const char *TAG = "bsp_touch";

#define TOUCH_XFER_TIMEOUT_MS 50
#define TOUCH_SCL_HZ          100000 /* 底板仅内部弱上拉，400k 会丢位导致坐标变 1 */

/* 常见 1.5" 圆屏触摸 IC 的 7 位 I2C 地址（按可能性排序） */
static const uint8_t s_candidate_addrs[] = {0x15, 0x38, 0x1A, 0x5A, 0x14, 0x5D, 0x2E};

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static uint8_t s_addr;

static bool is_candidate(uint8_t addr)
{
    for (size_t i = 0; i < sizeof(s_candidate_addrs); i++) {
        if (s_candidate_addrs[i] == addr) {
            return true;
        }
    }
    return false;
}

int bsp_touch_scan(uint8_t *addrs, int max)
{
    if (!s_bus) {
        return 0;
    }
    int found = 0;
    for (uint16_t a = 0x08; a <= 0x77; a++) {
        if (i2c_master_probe(s_bus, a, 20) == ESP_OK) {
            ESP_LOGI(TAG, "I2C device found at 0x%02X%s", a, is_candidate((uint8_t)a) ? " (touch candidate)" : "");
            if (addrs && found < max) {
                addrs[found] = (uint8_t)a;
            }
            found++;
        }
    }
    if (found == 0) {
        ESP_LOGW(TAG, "no I2C device found (check SDA=IO%d SCL=IO%d, 3V3/GND)", PIN_TOUCH_SDA, PIN_TOUCH_SCL);
    }
    return found;
}

esp_err_t bsp_touch_init(void)
{
    if (s_bus && s_dev) {
        return ESP_OK;
    }
    if (!s_bus) {
        i2c_master_bus_config_t buscfg = {0};
        buscfg.i2c_port = I2C_NUM_0;
        buscfg.sda_io_num = PIN_TOUCH_SDA;
        buscfg.scl_io_num = PIN_TOUCH_SCL;
        buscfg.clk_source = I2C_CLK_SRC_DEFAULT;
        buscfg.glitch_ignore_cnt = 7;
        buscfg.flags.enable_internal_pullup = true;
        esp_err_t err = i2c_new_master_bus(&buscfg, &s_bus);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "i2c_new_master_bus failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    if (!s_dev) {
        for (size_t i = 0; i < sizeof(s_candidate_addrs); i++) {
            if (i2c_master_probe(s_bus, s_candidate_addrs[i], 30) == ESP_OK) {
                s_addr = s_candidate_addrs[i];
                break;
            }
        }
        if (s_addr == 0) {
            ESP_LOGW(TAG, "no known touch controller found; run 'scan' for full I2C scan");
            return ESP_ERR_NOT_FOUND;
        }
        i2c_device_config_t devcfg = {0};
        devcfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        devcfg.device_address = s_addr;
        devcfg.scl_speed_hz = TOUCH_SCL_HZ;
        esp_err_t err = i2c_master_bus_add_device(s_bus, &devcfg, &s_dev);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "i2c_master_bus_add_device failed: %s", esp_err_to_name(err));
            return err;
        }
        ESP_LOGI(TAG, "touch device at 0x%02X (CST816 family -> reg 0x01..0x06 polling)", s_addr);
        if (s_addr == 0x15) {
            /* DisAutoSleep(0xFE) 非零=禁用自动休眠，避免待机/休眠态下寄存器数据不刷新 */
            uint8_t v = 0xFF;
            esp_err_t werr = i2c_master_transmit(s_dev, (uint8_t[]){0xFE, v}, 2, TOUCH_XFER_TIMEOUT_MS);
            if (werr == ESP_OK) {
                ESP_LOGI(TAG, "CST816 auto-sleep disabled (reg 0xFE=0xFF)");
            } else {
                ESP_LOGW(TAG, "write reg 0xFE failed: %s", esp_err_to_name(werr));
            }
        }
        if (s_addr == 0x15) {
            /* CST816 芯片 ID 寄存器 0xA7；读不到不影响触摸 */
            uint8_t id = 0;
            for (int i = 0; i < 3; i++) {
                if (bsp_touch_read_reg(0xA7, &id, 1) == ESP_OK) {
                    break;
                }
            }
            ESP_LOGI(TAG, "CST816 chip id reg 0xA7 = 0x%02X", id);
        }
    }
    return ESP_OK;
}

bool bsp_touch_is_ready(void)
{
    return s_dev != NULL;
}

uint8_t bsp_touch_addr(void)
{
    return s_addr;
}

esp_err_t bsp_touch_read_reg(uint8_t reg, uint8_t *buf, size_t len)
{
    if (!s_dev) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, TOUCH_XFER_TIMEOUT_MS);
}

esp_err_t bsp_touch_read(bsp_touch_point_t *pt)
{
    if (!pt) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(pt, 0, sizeof(*pt));
    if (!s_dev) {
        return ESP_ERR_INVALID_STATE;
    }
    /* 0x01 gesture, 0x02 finger num, 0x03..0x06 XH XL YH YL */
    uint8_t buf[6];
    esp_err_t err = bsp_touch_read_reg(0x01, buf, sizeof(buf));
    if (err != ESP_OK) {
        return err;
    }
    pt->gesture = buf[0];
    uint8_t fingers = buf[1] & 0x0F;
    if (fingers > 0 && fingers < 6) {
        pt->pressed = true;
        pt->x = (uint16_t)(((buf[2] & 0x0F) << 8) | buf[3]);
        pt->y = (uint16_t)(((buf[4] & 0x0F) << 8) | buf[5]);
    }
    return ESP_OK;
}

esp_err_t bsp_touch_read_raw(uint8_t buf[7])
{
    if (!buf) {
        return ESP_ERR_INVALID_ARG;
    }
    return bsp_touch_read_reg(0x01, buf, 7);
}
