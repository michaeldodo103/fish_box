#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 板载 BOOT 键（GPIO0，按下为低电平）：轮询 + 消抖 + 短按/长按识别 */

typedef enum {
    BSP_BTN_NONE = 0,
    BSP_BTN_SHORT, /* 按下后 < 1.2s 释放 */
    BSP_BTN_LONG,  /* 按住满 1.2s 立即触发一次（松开不再报短按） */
} bsp_btn_event_t;

esp_err_t bsp_button_init(void);
bool bsp_button_is_ready(void);
/* 每 5~20ms 调一次；返回本次新产生的事件 */
bsp_btn_event_t bsp_button_poll(void);
/* 调试用：当前引脚电平（0=按下）与事件计数 */
int bsp_button_level(void);
void bsp_button_counters(uint32_t *short_n, uint32_t *long_n);

#ifdef __cplusplus
}
#endif
