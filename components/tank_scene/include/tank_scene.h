#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 水族箱场景层：静态层（背景）缓存在 PSRAM，引擎负责昼夜、脏区恢复、推屏；
 * P1 起拆出主题表（tank_theme），主题只提供背景绘制 / 植物 / 鱼种参数。
 * 纯单机：昼夜由虚拟时钟驱动（默认 1 天 = 600 s，可串口调整）。
 */

typedef struct {
    float fps;       /* 最近 1 秒窗口实测帧率（渲染任务里统计） */
    float tod;       /* 0..1，0=午夜 0.5=正午 */
    float day_sec;   /* 虚拟一天的现实秒数 */
    int level;       /* 当前亮度档 0..31 */
    int fish;
    int bubbles;
    int weeds;       /* 植物数量（水草 / 竹 + 荷） */
    float step_ms;   /* ts_step 平均耗时（ms，EMA） */
    float p_restore; /* 以下为最近 1 秒窗口的每帧平均耗时（ms） */
    float p_weeds;
    float p_bubbles;
    float p_fish;
    float p_bg;
    float p_ripple;  /* 顶部波光（含慢层列表登记） */
    float p_fg;      /* 前景剪影（含慢层列表登记） */
    int bg_builds;   /* 当前窗口内静态层重建次数 */
    int theme_idx;   /* 当前主题序号 */
    char theme[12];  /* 当前主题 id（ascii） */
    float rotate_sec;
    int rotate_enabled;
    int food;        /* 水中剩余食物颗粒 */
    int eaten;       /* 累计被吃掉的食物颗粒（本次上电） */
    int paused;      /* 1=暂停（鱼/气泡/食物/时钟停住，仍渲染） */
    /* M3.14 内容（水族馆/时钟）与时间 */
    int content_idx; /* 0=aquarium 1=clock */
    char content[12];
    int clock_style_idx;
    char clock_style[16];
    int clk_hh, clk_mm, clk_ss; /* 当前时钟读数（未校时固定 10:10:00） */
    int time_valid;             /* 1=已校时 */
    int ctod;                   /* 1=时钟页背景昼夜跟随真实时间 */
    int clk_bakes;              /* 当前统计窗口内时钟静态层烘焙次数 */
} ts_stats_t;

esp_err_t ts_init(void);
bool ts_is_ready(void);

/* 推进一帧：模拟 + 合成到 PSRAM 帧缓冲 + 标脏（不推屏，调用方随后 tr_flush） */
void ts_step(float dt);

/* 强制下一帧重建静态层并全屏推一遍（demo / selftest 结束回来时用） */
void ts_request_full_redraw(void);

/* 虚拟时钟 */
void ts_set_tod(float tod);          /* 0..1，0=午夜 0.5=正午 */
void ts_set_day_seconds(float sec);  /* 现实秒数/天，10..86400 */
void ts_get_stats(ts_stats_t *out);

/* ---- P1 主题 ---- */
int ts_theme_count(void);
const char *ts_theme_id(int idx);   /* "tropical" / "chinese" */
const char *ts_theme_name(int idx); /* 中文名 */
const char *ts_theme_bg(int idx);   /* "procedural" 或素材名 */
int ts_theme_find(const char *id);

/* 切换主题（下一帧生效，重建静态层并全屏重绘） */
esp_err_t ts_set_theme(int idx);
esp_err_t ts_set_theme_by_id(const char *id);
void ts_theme_next(void);
/* M3.13 背景左右滑动：dir>0 下一个 / dir<0 上一个（循环；重置轮换计时并持久化） */
void ts_bg_step(int dir);

/* 定时轮换：每 sec 秒切到下一主题；enable=false 或 sec<=0 关闭 */
void ts_set_rotation(float sec, bool enable);

/* ---- M3 交互 ---- */
/* 在 (x,y) 撒 n 颗食物（坐标自动夹进当前主题鱼巡游区）；返回实际生成数 */
int ts_feed(float x, float y, int n);
/* 在鱼巡游区中上部自动撒 n 颗（触摸/BOOT 键兜底用） */
int ts_feed_auto(int n);
/* 惊鱼：从 (x,y) 散开 2.4 s（水母不受影响） */
void ts_scare(float x, float y);
/* ---- M3.12 触摸反馈（软件层：触点光环 + 抬指水波） ---- */
/* 按住/移动时调用：在 (x,y) 显示触点光环（呼吸） */
void ts_touch_press(float x, float y);
/* 抬起时调用：触发扩散水波；kind: 0=点按(撒食) 1=切背景 2=长按 3=切内容 4=双击惊鱼，<0=仅取消触点 */
void ts_touch_release(float x, float y, int kind);
/* M3.13 顶部/底部名称提示条（HUD）：显示 UTF-8 文本约 1.2 s 后自动消失；NULL 或空串取消 */
void ts_hud_show(const char *text);
/* 暂停/继续模拟（触摸长按 2s 切换） */
void ts_set_paused(bool paused);
bool ts_is_paused(void);
/* 诊断用：关闭/恢复场景渲染（off 时 ts_step 不绘制也不标脏，屏幕静止） */
void ts_set_render(bool on);
/* 清除 NVS 设置并回默认（theme 0 / tod 0.42 / day 600 / rotate 600 on / content 0 / cstyle 0 / ctod on / 时间无效） */
esp_err_t ts_cfg_reset(void);

/* ---- M3.14 内容轴（上/下滑切换：0 aquarium 水族馆 / 1 clock 时钟） ---- */
int ts_content_count(void);
const char *ts_content_id(int idx);
const char *ts_content_name(int idx);
int ts_content_find(const char *id);
int ts_content_idx(void);
esp_err_t ts_content_set(int idx);
void ts_content_step(int dir); /* dir>0 下一个 / dir<0 上一个（循环） */
bool ts_content_is_clock(void);

/* ---- M3.14 时钟表盘（4 款去标识化经典腕表风格） ---- */
int ts_clock_style_count(void);
const char *ts_clock_style_id(int idx);
const char *ts_clock_style_name(int idx);
int ts_clock_style_idx(void);
esp_err_t ts_clock_style_set(int idx);
void ts_clock_style_step(int dir);
void ts_clock_set_tod_sync(bool on); /* 时钟页背景昼夜是否跟随真实时间 */
bool ts_clock_tod_sync(void);
bool ts_clock_idle(void); /* 时钟页且无 HUD/触摸反馈：调用方可让出 CPU */

/* ---- M3.14 时间源（UTC epoch 秒；本地时区固定 UTC+8，纯算术不依赖 TZ） ---- */
bool ts_time_valid(void);
int64_t ts_time_now(void); /* 未校时返回 0 */
bool ts_time_set_epoch(int64_t epoch);
bool ts_time_set_local(int year, int mon, int mday, int hh, int mm, int ss);
bool ts_time_format(char *buf, int n); /* 本地 "YYYY-MM-DD HH:MM:SS CST+8 (Mon)"；未校时返回 false */
void ts_time_civil(int *year, int *mon, int *mday, int *hh, int *mm, int *ss, int *wday);

#ifdef __cplusplus
}
#endif
