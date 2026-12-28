#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * M3.14 经典腕表表盘（去标识化命名，全部程序化绘制，不占素材分区）。
 * 静态层（表圈/刻度/纹理/时标/日期窗）烘焙进 ts_bg；指针每秒画进 ts_fb 并标脏。
 * 表盘外径 168 px（圆心 180,180），外圈 12 px 露出压暗背景。
 */

#define CLK_STYLE_COUNT 5
#define CLK_FACE_R_OUT 168.0f

const char *clk_style_id(int idx);   /* "emerald_diver" ... */
const char *clk_style_name(int idx); /* 中文名 */
int clk_style_find(const char *id);

/* 静态表盘烘焙：写入 ts_bg（调用方已把背景压暗）。date 为本地日期；valid=false 显示 "--" */
void clk_face_bake(int style, int year, int mon, int mday, bool valid);

/* 动态指针：写入 ts_fb 并 ts_add_rect 标脏；valid=false 时固定在 10:10:00 展示位 */
void clk_face_draw(int style, int hh, int mm, int ss, bool valid);
