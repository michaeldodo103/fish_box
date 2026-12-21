#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool pressed;
    uint16_t x;
    uint16_t y;
    uint8_t gesture;
} bsp_touch_point_t;

/* 建立触摸 I2C 总线（SDA=IO4, SCL=IO5），探测触摸地址并创建设备句柄 */
esp_err_t bsp_touch_init(void);

/* 返回是否已找到触摸设备 */
bool bsp_touch_is_ready(void);

/* 释放触摸设备句柄（保留 I2C 总线），用于通信中断后重新探测初始化 */
void bsp_touch_release(void);

/* 已识别到的触摸 I2C 地址（0 表示未找到） */
uint8_t bsp_touch_addr(void);

/* 扫描整条 I2C 总线，返回发现的设备数量，地址写入 addrs（最多 max 个） */
int bsp_touch_scan(uint8_t *addrs, int max);

/* 读触摸寄存器 */
esp_err_t bsp_touch_read_reg(uint8_t reg, uint8_t *buf, size_t len);

/* 写单个触摸寄存器（诊断/配置用） */
esp_err_t bsp_touch_write_reg(uint8_t reg, uint8_t val);

/* 轮询一次触摸状态（CST816 / FT6x36 寄存器布局兼容） */
esp_err_t bsp_touch_read(bsp_touch_point_t *pt);

/* 调试用：读 0x01..0x07 共 7 个原始字节（[0]=gesture,[1]=fingers,[2..3]=X,[4..5]=Y,[6]=?） */
esp_err_t bsp_touch_read_raw(uint8_t buf[7]);

#ifdef __cplusplus
}
#endif
