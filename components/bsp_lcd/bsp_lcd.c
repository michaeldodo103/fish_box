#include "bsp_lcd.h"

#include <string.h>

#include "bsp_pins.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "bsp_lcd";

/*
 * JD9855 QSPI 协议（直接走 SPI master 轮询传输，不用 esp_lcd 的中断+信号量路径——
 * 那条路径单次传输实测有 4~5ms 调度延迟）：
 *   命令帧（单线，32 bit）：线上字节序 [type=0x02][0x00][cmd][0x00]
 *   参数帧（单线，8 bit/字节）：参数原样
 *   颜色帧：先发单线 32 bit 头 [type=0x32][0x00][0x2C][0x00]（CS 保持），
 *           再发四线数据（SPI_TRANS_MODE_QIO，像素字节已交换为大端）
 * 所有命令/数据都在一次 acquire_bus 下连续发送，期间用 SPI_TRANS_CS_KEEP_ACTIVE 保持片选。
 */
#define LCD_FRAME_TYPE_CMD   0x02u
#define LCD_FRAME_TYPE_COLOR 0x32u
#define LCD_DMA_MAX          (LCD_H_RES * LCD_BAND_H * 2 + 8)

static spi_device_handle_t s_dev;
static uint8_t *s_dma_buf;
static uint16_t s_fill_band[LCD_H_RES * LCD_BAND_H];
static bool s_ready;
static bsp_lcd_timing_t s_tim;

typedef struct {
    uint8_t cmd;
    uint8_t len;
    uint8_t data[16];
} lcd_init_cmd_t;

/* JD9855 厂商初始化序列（TK015F5785 圆屏 360x360，来源：模组厂 ESP-IDF 驱动移植版） */
static const lcd_init_cmd_t s_init_cmds[] = {
    {0xFF, 3,  {0x20, 0x10, 0x00}},
    {0x36, 1,  {0x00}},
    {0x3A, 1,  {0x55}},
    {0xDE, 1,  {0x00}},
    {0xDF, 2,  {0x98, 0x55}},
    {0xCE, 2,  {0x0D, 0x00}},
    {0xD8, 2,  {0x08, 0x00}},
    {0xB2, 1,  {0x30}},
    {0xB7, 4,  {0x01, 0x35, 0x01, 0x5D}},
    {0xBB, 6,  {0x1B, 0x64, 0xE3, 0x34, 0x3E, 0xF3}},
    {0xBC, 4,  {0x00, 0x1A, 0xF3, 0xC0}},
    {0xC0, 2,  {0x22, 0xC1}},
    {0xC3, 11, {0x00, 0x01, 0x8D, 0x0B, 0x08, 0x48, 0x07, 0x04, 0x62, 0x30, 0x30}},
    {0xC4, 11, {0x40, 0x00, 0xAD, 0x68, 0x37, 0x07, 0x04, 0x16, 0x43, 0x07, 0x04}},
    {0xC8, 16, {0x3F, 0x2D, 0x22, 0x1D, 0x1D, 0x1F, 0x1B, 0x1C, 0x1B, 0x1B, 0x17, 0x0D, 0x09, 0x05, 0x01, 0x02}},
    {0xC8, 16, {0x3F, 0x2D, 0x22, 0x1D, 0x1D, 0x1F, 0x1B, 0x1C, 0x1B, 0x1B, 0x17, 0x0D, 0x09, 0x05, 0x01, 0x02}},
    {0xD3, 2,  {0x28, 0x13}},
    {0xD9, 6,  {0x00, 0x00, 0xFF, 0x00, 0xF0, 0x00}},
    {0xDE, 1,  {0x01}},
    {0xB7, 8,  {0x17, 0xA7, 0x64, 0x3B, 0x06, 0x36, 0x18, 0x18}},
    {0xBE, 1,  {0x00}},
    {0xC1, 4,  {0x04, 0x40, 0x90, 0x08}},
    {0xC2, 4,  {0x00, 0x16, 0xDA, 0xE7}},
    {0xC4, 2,  {0x72, 0x12}},
    {0xC7, 6,  {0x00, 0x00, 0x02, 0x32, 0x10, 0x32}},
    {0xC8, 6,  {0x00, 0x00, 0x0B, 0x32, 0x12, 0x2E}},
    {0xC9, 5,  {0x00, 0x0A, 0x08, 0x06, 0x04}},
    {0xCA, 5,  {0x1E, 0x1F, 0x10, 0x17, 0x18}},
    {0xCB, 5,  {0x01, 0x0B, 0x09, 0x07, 0x05}},
    {0xCC, 5,  {0x1E, 0x1F, 0x11, 0x17, 0x18}},
    {0xCD, 5,  {0x31, 0x25, 0x27, 0x29, 0x2B}},
    {0xCE, 5,  {0x3F, 0x3E, 0x21, 0x37, 0x38}},
    {0xCF, 5,  {0x30, 0x24, 0x26, 0x28, 0x2A}},
    {0xD0, 5,  {0x3F, 0x3E, 0x20, 0x37, 0x38}},
    {0xD1, 5,  {0x06, 0x30, 0xA5, 0xDB, 0x30}},
    {0xD3, 6,  {0x3B, 0x08, 0x00, 0x00, 0x00, 0x00}},
    {0xD4, 6,  {0x67, 0x00, 0x00, 0x01, 0x00, 0x01}},
    {0xD5, 7,  {0x10, 0x10, 0x07, 0x07, 0x0F, 0x94, 0x26}},
    {0xD6, 3,  {0x00, 0x00, 0x40}},
    {0xD7, 3,  {0x01, 0x84, 0x20}},
    {0xDE, 1,  {0x02}},
    {0xB6, 1,  {0x1C}},
    {0xDE, 1,  {0x00}},
    {0x2A, 4,  {0x00, 0x00, 0x01, 0x67}},
    {0x2B, 4,  {0x00, 0x00, 0x01, 0x67}},
    {0x35, 0,  {0}},
    {0x36, 1,  {0x00}},
    {0x3A, 1,  {0x55}},
    {0xDE, 1,  {0x00}},
    {0x11, 0,  {0}}, /* SLPOUT，后接 120ms */
    {0x29, 0,  {0}}, /* DISPON，后接 10ms */
};

/* 单次轮询传输（不经过中断/信号量）；CS 默认在事务结束自动拉高，keep_cs 时保持 */
static esp_err_t spi_tx(const void *buf, size_t len, bool keep_cs, uint32_t flags)
{
    spi_transaction_t t = {0};
    t.length = len * 8;
    t.tx_buffer = buf;
    t.flags = flags | (keep_cs ? SPI_TRANS_CS_KEEP_ACTIVE : 0);
    return spi_device_polling_transmit(s_dev, &t);
}

static esp_err_t send_cmd(uint8_t cmd, const uint8_t *param, size_t len)
{
    uint8_t frame[4] = {LCD_FRAME_TYPE_CMD, 0x00, cmd, 0x00};
    esp_err_t ret = spi_tx(frame, 4, len > 0, 0);
    if (ret != ESP_OK || len == 0) {
        return ret;
    }
    return spi_tx(param, len, false, 0);
}

bool bsp_lcd_is_ready(void)
{
    return s_ready;
}

const char *bsp_lcd_driver_name(void)
{
    return "JD9855 QSPI (vendor init, 360x360, polling)";
}

esp_err_t bsp_lcd_set_window(int x0, int y0, int x1, int y1)
{
    uint8_t caset[4] = {(uint8_t)(x0 >> 8), (uint8_t)(x0 & 0xFF),
                        (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFF)};
    uint8_t raset[4] = {(uint8_t)(y0 >> 8), (uint8_t)(y0 & 0xFF),
                        (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFF)};
    esp_err_t ret = send_cmd(0x2A, caset, sizeof(caset));
    if (ret != ESP_OK) {
        return ret;
    }
    return send_cmd(0x2B, raset, sizeof(raset));
}

esp_err_t bsp_lcd_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    s_dma_buf = (uint8_t *)heap_caps_malloc(LCD_DMA_MAX, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_dma_buf) {
        ESP_LOGE(TAG, "alloc dma buf %u failed", (unsigned)LCD_DMA_MAX);
        return ESP_ERR_NO_MEM;
    }

    spi_bus_config_t buscfg = {0};
    buscfg.sclk_io_num = PIN_LCD_SCK;
    buscfg.data0_io_num = PIN_LCD_D0;
    buscfg.data1_io_num = PIN_LCD_D1;
    buscfg.data2_io_num = PIN_LCD_D2;
    buscfg.data3_io_num = PIN_LCD_D3;
    buscfg.max_transfer_sz = LCD_DMA_MAX;
    esp_err_t ret = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret));
        return ret;
    }

    spi_device_interface_config_t devcfg = {0};
    devcfg.mode = 3;
    devcfg.clock_speed_hz = 20 * 1000 * 1000;
    devcfg.spics_io_num = PIN_LCD_CS;
    devcfg.queue_size = 1;
    devcfg.flags = SPI_DEVICE_HALFDUPLEX;
    ret = spi_bus_add_device(SPI2_HOST, &devcfg, &s_dev);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_device failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 长期持有总线：后续所有事务都用轮询 + CS_KEEP_ACTIVE，无需反复 acquire/release */
    ret = spi_device_acquire_bus(s_dev, portMAX_DELAY);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_device_acquire_bus failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 软复位 + 厂商初始化序列 */
    ret = send_cmd(0x01, NULL, 0); /* SWRESET */
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SWRESET failed: %s", esp_err_to_name(ret));
        return ret;
    }
    vTaskDelay(pdMS_TO_TICKS(20));

    for (size_t i = 0; i < sizeof(s_init_cmds) / sizeof(s_init_cmds[0]); i++) {
        const lcd_init_cmd_t *c = &s_init_cmds[i];
        ret = send_cmd(c->cmd, c->len ? c->data : NULL, c->len);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "init cmd 0x%02X failed: %s", c->cmd, esp_err_to_name(ret));
            return ret;
        }
        if (c->cmd == 0x11) {
            vTaskDelay(pdMS_TO_TICKS(120));
        } else if (c->cmd == 0x29) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    s_ready = true;
    ESP_LOGI(TAG, "init OK: %s, sclk=%d d0=%d d1=%d d2=%d d3=%d cs=%d, pclk=20MHz",
             bsp_lcd_driver_name(), PIN_LCD_SCK, PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2,
             PIN_LCD_D3, PIN_LCD_CS);
    return ESP_OK;
}

esp_err_t bsp_lcd_draw_bitmap(int x, int y, int w, int h,
                              const uint16_t *rgb565, size_t stride_px)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (w <= 0 || h <= 0 || !rgb565) {
        return ESP_OK;
    }
    if (x < 0 || y < 0 || x + w > LCD_H_RES || y + h > LCD_V_RES) {
        ESP_LOGE(TAG, "bitmap out of screen: x=%d y=%d w=%d h=%d", x, y, w, h);
        return ESP_ERR_INVALID_ARG;
    }
    size_t need = (size_t)w * (size_t)h * 2;
    if (need > LCD_DMA_MAX) {
        ESP_LOGE(TAG, "bitmap %dx%d exceeds band dma buffer, split it first", w, h);
        return ESP_ERR_INVALID_ARG;
    }

    int64_t t0 = esp_timer_get_time();
    esp_err_t ret = bsp_lcd_set_window(x, y, x + w - 1, y + h - 1);
    if (ret != ESP_OK) {
        return ret;
    }
    int64_t t1 = esp_timer_get_time();

    /* RGB565 小端 -> 线上大端（逐像素交换字节） */
    for (int row = 0; row < h; row++) {
        const uint16_t *src = rgb565 + (size_t)row * stride_px;
        uint8_t *dst = s_dma_buf + (size_t)row * (size_t)w * 2;
        for (int i = 0; i < w; i++) {
            uint16_t c = src[i];
            dst[i * 2] = (uint8_t)(c >> 8);
            dst[i * 2 + 1] = (uint8_t)(c & 0xFF);
        }
    }
    int64_t t2 = esp_timer_get_time();

    uint8_t hdr[4] = {LCD_FRAME_TYPE_COLOR, 0x00, 0x2C, 0x00};
    ret = spi_tx(hdr, 4, true, 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "tx color header failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = spi_tx(s_dma_buf, need, false, SPI_TRANS_MODE_QIO);
    int64_t t3 = esp_timer_get_time();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "tx color failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_tim.win_ms += (float)(t1 - t0) / 1000.0f;
    s_tim.swap_ms += (float)(t2 - t1) / 1000.0f;
    s_tim.tx_ms += (float)(t3 - t2) / 1000.0f;
    s_tim.calls++;
    return ESP_OK;
}

void bsp_lcd_timing_take(bsp_lcd_timing_t *out)
{
    if (out) {
        *out = s_tim;
    }
    memset(&s_tim, 0, sizeof(s_tim));
}

esp_err_t bsp_lcd_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (w <= 0 || h <= 0) {
        return ESP_OK;
    }
    if (x < 0 || y < 0 || x + w > LCD_H_RES || y + h > LCD_V_RES || w > LCD_H_RES) {
        return ESP_ERR_INVALID_ARG;
    }

    int y_end = y + h;
    int yy = y;
    while (yy < y_end) {
        int rows = y_end - yy;
        if (rows > LCD_BAND_H) {
            rows = LCD_BAND_H;
        }
        uint16_t *dst = s_fill_band;
        for (int r = 0; r < rows; r++) {
            for (int c = 0; c < w; c++) {
                dst[c] = color;
            }
            dst += w;
        }
        esp_err_t ret = bsp_lcd_draw_bitmap(x, yy, w, rows, s_fill_band, (size_t)w);
        if (ret != ESP_OK) {
            return ret;
        }
        yy += rows;
    }
    return ESP_OK;
}
