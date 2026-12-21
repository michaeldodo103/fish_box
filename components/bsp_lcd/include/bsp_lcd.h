#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LCD_H_RES      360
#define LCD_V_RES      360
#define LCD_RADIUS     180
#define LCD_RADIUS_SQ  (LCD_RADIUS * LCD_RADIUS)

/* 推屏时的分带高度（行），DMA 缓冲 = 360 * 40 * 2 = 28800 B */
#define LCD_BAND_H     40

/* 初始化 QSPI 总线、面板 IO 并发送 JD9855 厂商初始化序列 */
esp_err_t bsp_lcd_init(void);

bool bsp_lcd_is_ready(void);

/* 驱动说明字符串，如 "JD9855 QSPI init (vendor seq)" */
const char *bsp_lcd_driver_name(void);

/* 设置写窗口（含首尾） */
esp_err_t bsp_lcd_set_window(int x0, int y0, int x1, int y1);

/*
 * 推送一块矩形区域。rgb565 为小端主机序（uint16_t），stride_px 为源图每行像素数。
 * 内部做字节交换并阻塞等待 DMA 完成。
 */
esp_err_t bsp_lcd_draw_bitmap(int x, int y, int w, int h,
                              const uint16_t *rgb565, size_t stride_px);

/* 用纯色填充矩形 */
esp_err_t bsp_lcd_fill_rect(int x, int y, int w, int h, uint16_t color);

/* 自上次 take 以来 draw_bitmap 的累计分段耗时（ms），调试用 */
typedef struct {
    float win_ms;  /* set_window 命令 */
    float swap_ms; /* 字节交换 */
    float tx_ms;   /* 下发 tx_color */
    float wait_ms; /* 等待 DMA 完成（含 isr + wake） */
    float isr_ms;  /* tx_color 返回 -> 完成回调触发 */
    float wake_ms; /* 完成回调 -> 任务被唤醒 */
    int calls;     /* 调用次数 */
} bsp_lcd_timing_t;
void bsp_lcd_timing_take(bsp_lcd_timing_t *out);

#ifdef __cplusplus
}
#endif
