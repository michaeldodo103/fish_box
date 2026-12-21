#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "tank_theme.h"

/* 鱼：精灵生成（纺锤 / 锦鲤 / 圆身 / 细长 / 水母）、巡游状态机、带脊柱弯曲与俯仰的绘制 */

typedef struct {
    float x, y, vx, vy, tx, ty, phase, speed;
    float eat_cd;      /* 吃一颗后的咀嚼冷却（秒），期间仍追食但不吞 */
    float pitch;       /* 俯仰角（弧度，正=头朝下） */
    float zk, zt;      /* 深度缩放 0.72..1.10 与目标值：远小近大 */
    float z_base;      /* 本鱼的深度基准档（鱼群按黄金分割错开，便于纵深分层） */
    float z_timer;     /* 下次改变深度的时间 */
    float turn_t, turn_dur; /* 掉头动画剩余/总时长（水平压扁再翻开） */
    float thrust, thrust_t; /* 推进力度 0..1 与冲刺/滑行节律计时 */
    float want_dir_t;  /* 反向意图累计时长（去抖） */
    int turn_from, want_dir, thrusting;
    int dir;
    int w, h;
    float cx, cy;      /* 精灵内鱼体中心（像素坐标） */
    uint16_t *spr_r;   /* 朝右精灵；朝左由绘制时镜像映射，无需 spr_l */
    uint16_t body, belly, fin, patch;
    uint8_t shape, pat;
    int8_t idx;        /* 在鱼表中的下标 */
    int8_t leader;     /* 群游群首下标；-1=无 */
    uint8_t school;    /* 0 独游 / 1 群首 / 2 跟游 */
    uint8_t slot;      /* 群内槽位（群首=0） */
    uint8_t ready;     /* 初始化完成（鱼表里可参与目标避让/群游） */
    float y_lo, y_hi;  /* 期望活动水层（占鱼区纵向 0..1），0/0=全区 */
} fish_t;

void fish_init(fish_t *f, const fish_spec_t *sp, int idx);
void fish_free(fish_t *f);
/* 排序用纵深（深度档 × 纵向透视：画面下方更近更大、上方更远更雾） */
float fish_sort_depth(const fish_t *f);
/* 鱼体投影（软阴影）：须在绘制所有鱼之前调用；内部按深度/体型自动淡入淡出 */
void fish_draw_shadow(const fish_t *f);
void fish_step_and_draw(fish_t *f, float dt, int b256);
