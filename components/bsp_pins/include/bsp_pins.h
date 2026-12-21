#pragma once

/* =====================================================================
 * 全部接线集中在这里，改线只改这个文件（与 2026-12-20 实拍接线一致）
 * 底板 TK015F5785_PB：
 *   左 4 针 GH：SDA SCL 3V3 GND   （触摸 I2C，同时并供屏电源）
 *   右 6 针 GH：CS SCK D1 D0 D2 D3（QSPI 显示）
 * ===================================================================== */

/* QSPI 显示 */
#define PIN_LCD_SCK   6
#define PIN_LCD_D0    15
#define PIN_LCD_D1    7
#define PIN_LCD_D2    11
#define PIN_LCD_D3    12
#define PIN_LCD_CS    16

/* 触摸 I2C */
#define PIN_TOUCH_SDA 4
#define PIN_TOUCH_SCL 5

/* 板载资源（M3 起使用） */
#define PIN_BUTTON_BOOT 0
#define PIN_LED_RGB     48
