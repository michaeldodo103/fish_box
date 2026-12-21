#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * M1 渲染层：PSRAM 整帧缓冲（360x360 RGB565）+ 脏区 / 分带 DMA 推屏 + 圆形裁剪。
 * 所有绘制直接写 PSRAM 帧缓冲；tr_flush() 只把有改动的区域按 40 行一带推到圆屏，
 * 圆外像素在 flush 时强制为黑（0），调用方无需关心圆形遮罩。
 */

typedef struct {
    int frames;
    float avg_ms;  /* 每帧渲染 + 推屏平均耗时 */
    float min_ms;
    float max_ms;
    float fps;
    float full_ms; /* 一次整帧推屏（360x360 全屏）耗时，用于算 QSPI 带宽上限 */
} tr_fps_stats_t;

esp_err_t tr_init(void);
bool tr_is_ready(void);

/* 整帧填充纯色 / 矩形填充（自动标脏） */
void tr_fill(uint16_t color);
void tr_fill_rect(int x, int y, int w, int h, uint16_t color);

/* 精灵 blit：key 为透明色（等于 key 的像素不写入）；自动标脏 */
void tr_blit(int x, int y, const uint16_t *pix, int w, int h, uint16_t key);

/* 把当前脏区推到屏幕并清空脏标记 */
esp_err_t tr_flush(void);

/* 上一次 tr_flush 的统计：推送像素数 / 传输次数 / 耗时 ms（含 LCD 分段） */
typedef struct {
    uint32_t px;
    int calls;
    float ms;
    float win_ms, swap_ms, tx_ms, wait_ms;
    float isr_ms, wake_ms;
} tr_flush_stats_t;
void tr_get_flush_stats(tr_flush_stats_t *out);

/* 标脏整屏（下一帧全推） */
void tr_invalidate(void);

/*
 * M2 场景层用：直接取帧缓冲指针（PSRAM，360x360 RGB565 小端）自绘像素，
 * 画完用 tr_mark_dirty 标脏，再由 tr_flush() 推屏。
 */
uint16_t *tr_framebuffer(void);
void tr_mark_dirty(int x, int y, int w, int h);

/* M1 验收：8 个运动精灵 + 静态渐变背景，测每帧耗时（阻塞运行，须在渲染任务里调用） */
esp_err_t tr_fps_demo(int frames, tr_fps_stats_t *out);

#ifdef __cplusplus
}
#endif
