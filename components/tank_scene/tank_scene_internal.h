#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "bsp_lcd.h"

/* tank_scene 内部共享：引擎与各主题/鱼形文件之间的小工具与状态 */

#define TS_W LCD_H_RES
#define TS_H LCD_V_RES
#define TS_PI 3.14159265f

extern uint16_t *ts_fb;
extern uint16_t *ts_bg;
extern float ts_t;
extern uint32_t ts_rng;
extern float ts_fish_xmin, ts_fish_xmax, ts_fish_ymin, ts_fish_ymax;

int ts_imin(int a, int b);
int ts_imax(int a, int b);
uint32_t ts_rnd32(void);
float ts_frand(void);
int ts_irand(int n);
uint16_t ts_rgb565i(int r, int g, int b);
uint16_t ts_dim565(uint16_t c, int b256);
uint32_t ts_hash2(int x, int y);
/* 相位随运行时间线性增长；newlib 的 sinf 对 |x| > ~128 走慢速大参数归约（实测慢 ~8 倍），
 * 所以一律先把角度折回 [-pi, pi] 再调 sinf。 */
float ts_wsinf(float a);
void ts_put_px(int x, int y, uint16_t c);
void ts_add_rect(int x, int y, int w, int h);

/* 主题共用：亮度档 → 0..256 调光系数；加载素材底图（缺失返回 false）；在 ts_bg 上叠加柔光 */
int ts_lvl_to_b256(int lvl);
bool ts_bg_load_asset(const char *asset, int lvl);
void ts_bg_add_glow(int cx, int cy, int r, float k, float dr, float dg, float db);

/* M3 喂食/惊鱼（鱼形文件调用） */
/* 找离 (fx,fy) 最近且在吸引半径内的食物，写入位置；无则返回 false */
bool ts_food_seek(float fx, float fy, float *ox, float *oy);
/* 吃掉 (fx,fy) 半径 r 内的最近食物；吃到返回 true */
bool ts_food_eat(float fx, float fy, float r);
/* 惊鱼状态：剩余时间 > 0 返回 true 并写惊慌源坐标 */
bool ts_scare_get(float *sx, float *sy);
