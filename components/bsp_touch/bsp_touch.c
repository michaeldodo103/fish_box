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

/* 官方 esp_lcd_touch_ft5x06 组件初始化写入的阈值寄存器组（归档文档 3.5；芯片实测 0x15 即 CST820，同族寄存器表）。
 * 注意：官方组件不写 0xFE（DisAutoSleep），本驱动也不写，避免改变芯片默认的休眠/扫描行为。 */
static const uint8_t s_ft5x06_init[][2] = {
    {0x80, 70}, /* THGROUP            */
    {0x81, 60}, /* THPEAK             */
    {0x82, 16}, /* THCAL              */
    {0x83, 60}, /* THWATER            */
    {0x84, 10}, /* THTEMP             */
    {0x85, 20}, /* THDIFF             */
    {0x87, 2},  /* TIME_ENTER_MONITOR */
    {0x88, 12}, /* PERIODACTIVE       */
    {0x89, 40}, /* PERIODMONITOR      */
};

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
            static bool s_warned;
            if (!s_warned) {
                s_warned = true;
                ESP_LOGW(TAG, "no known touch controller found (chip may be auto-sleeping; wakes on touch); "
                              "run 'scan' for full I2C scan");
            }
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
        ESP_LOGI(TAG, "touch device at 0x%02X (CST8xx family -> reg 0x02/0x03..0x08 polling, official ft5x06 style)",
                 s_addr);
        /* 对齐官方 ft5x06 组件初始化：写阈值寄存器组（官方不写 0xFE，此处同样不写） */
        int ok = 0;
        for (size_t i = 0; i < sizeof(s_ft5x06_init) / sizeof(s_ft5x06_init[0]); i++) {
            if (bsp_touch_write_reg(s_ft5x06_init[i][0], s_ft5x06_init[i][1]) == ESP_OK) {
                ok++;
            }
        }
        /* 关闭自动休眠：CST820 空闲约 1.4s 会进入深睡（I2C 完全不应答，且首次触摸仅唤醒不报坐标）。
         * 本驱动是 40ms 轮询读取，必须保持芯片常醒；阈值组仍按官方 ft5x06 写入。 */
        if (s_addr == 0x15) {
            esp_err_t werr = bsp_touch_write_reg(0xFE, 0xFF);
            uint8_t rb = 0;
            esp_err_t rerr = bsp_touch_read_reg(0xFE, &rb, 1);
            ESP_LOGI(TAG, "CST820 auto-sleep disabled: write 0xFE=0xFF %s, readback %s0x%02X",
                     werr == ESP_OK ? "ok" : esp_err_to_name(werr), rerr == ESP_OK ? "" : "ERR ", rb);
        }
        /* 芯片/项目/固件 ID：0xA7 为型号（CST820 = 0xB7） */
        uint8_t id = 0, proj = 0, fw = 0;
        for (int i = 0; i < 3; i++) {
            if (bsp_touch_read_reg(0xA7, &id, 1) == ESP_OK) {
                break;
            }
        }
        bsp_touch_read_reg(0xA8, &proj, 1);
        bsp_touch_read_reg(0xA9, &fw, 1);
        ESP_LOGI(TAG, "touch init: id=0x%02X proj=0x%02X fw=0x%02X, ft5x06 thresholds %d/%u ok", id, proj, fw,
                 ok, (unsigned)(sizeof(s_ft5x06_init) / sizeof(s_ft5x06_init[0])));
    }
    return ESP_OK;
}

bool bsp_touch_is_ready(void)
{
    return s_dev != NULL;
}

void bsp_touch_release(void)
{
    if (s_dev) {
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
    }
    s_addr = 0;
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

esp_err_t bsp_touch_write_reg(uint8_t reg, uint8_t val)
{
    if (!s_dev) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), TOUCH_XFER_TIMEOUT_MS);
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
    /* 对齐官方 ft5x06：先读手指数 0x02，再从 0x03 连读 6 字节（XH XL YH YL + 权重/杂项） */
    uint8_t n = 0;
    esp_err_t err = bsp_touch_read_reg(0x02, &n, 1);
    if (err != ESP_OK) {
        return err;
    }
    n &= 0x0F;
    if (n == 0 || n > 5) {
        return ESP_OK;
    }
    uint8_t d[6];
    err = bsp_touch_read_reg(0x03, d, sizeof(d));
    if (err != ESP_OK) {
        return err;
    }
    pt->pressed = true;
    pt->x = (uint16_t)(((d[0] & 0x0F) << 8) | d[1]);
    pt->y = (uint16_t)(((d[2] & 0x0F) << 8) | d[3]);
    return ESP_OK;
}

esp_err_t bsp_touch_read_raw(uint8_t buf[7])
{
    if (!buf) {
        return ESP_ERR_INVALID_ARG;
    }
    return bsp_touch_read_reg(0x01, buf, 7);
}
