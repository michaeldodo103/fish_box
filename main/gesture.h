#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * M3.13 触摸手势状态机（纯逻辑，不依赖 ESP 外设，可主机测试/串口 sim 注入）。
 *
 * 判定（屏幕坐标，y 向下；dx,dy 为相对按下起点的净位移）：
 *   - 点按 / 长按：全过程距起点 < tap_max_dist；
 *       时长 >= long_ms -> LONG_PRESS；否则 TAP；两次 TAP 间隔 <= dbl_ms 且位置 <= dbl_dist -> DOUBLE_TAP。
 *   - 滑动：净位移先达到 lock_dist 且主方向分量 >= axis_ratio * 次方向分量 -> 锁定轴向 H/V；
 *       沿锁定轴达到 commit_dist -> 立即输出 SWIPE_*（方向由符号决定：左/右/上/下）。
 *       每次按压最多输出一次 swipe/long，触发后本次按压剩余帧不再输出事件。
 *   - 未锁定或斜向抬起 -> 忽略（无事件）。
 */

typedef enum {
    GEST_NONE = 0,
    GEST_TAP,
    GEST_DOUBLE_TAP,
    GEST_LONG_PRESS,
    GEST_SWIPE_LEFT,  /* 手指向左：dx <= -commit_dist（背景 下一个） */
    GEST_SWIPE_RIGHT, /* 手指向右：dx >= +commit_dist（背景 上一个） */
    GEST_SWIPE_UP,    /* 手指向上：dy <= -commit_dist（内容 下一个） */
    GEST_SWIPE_DOWN,  /* 手指向下：dy >= +commit_dist（内容 上一个） */
} gesture_event_t;

typedef struct {
    int tap_max_dist;   /* 点按容差（px，欧氏距离） */
    int lock_dist;      /* 轴向锁定距离（px，单轴分量） */
    int commit_dist;    /* 切换触发距离（px，锁定轴分量） */
    int axis_ratio_pct; /* 主/次方向分量比例（百分比，如 135 = 1.35x） */
    int long_ms;        /* 长按阈值（ms） */
    int dbl_ms;         /* 双击最大间隔（ms） */
    int dbl_dist;       /* 双击最大位置差（px） */
    int rearm_ms;       /* 滑动触发后重新武装间隔（ms） */
} gesture_cfg_t;

typedef struct {
    gesture_cfg_t cfg;
    bool down;             /* 当前处于按压中 */
    int64_t press_ms;      /* 按下时刻 */
    float x0, y0;          /* 按下起点 */
    float x, y;            /* 最新坐标 */
    float max_d2;          /* 按压期间距起点的最大距离平方 */
    int locked;            /* 0=未锁定 1=横向 2=纵向 */
    bool consumed;         /* 本次按压已消费（触发过事件/冷却期内） */
    int64_t last_swipe_ms; /* 最近一次滑动触发时刻（冷却） */
    bool has_last_tap;     /* 上一次点按信息（双击判定） */
    int64_t last_tap_ms;
    float last_tap_x, last_tap_y;
} gesture_t;

void gesture_default_cfg(gesture_cfg_t *cfg);
void gesture_init(gesture_t *g, const gesture_cfg_t *cfg);
/* 重置按压状态（保留双击/冷却历史之外的运行态全部清空；用于触摸失去/兜底切换） */
void gesture_reset(gesture_t *g);
/* 喂入一次触摸采样（pressed=true 带当前坐标；pressed=false 表示抬起/释放）；返回事件（最多一个） */
gesture_event_t gesture_feed(gesture_t *g, bool pressed, float x, float y, int64_t now_ms);
const char *gesture_event_name(gesture_event_t ev);

#ifdef __cplusplus
}
#endif
