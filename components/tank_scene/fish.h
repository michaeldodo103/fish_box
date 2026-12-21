#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "tank_theme.h"

/* 鱼：精灵生成（纺锤 / 锦鲤）、巡游状态机、带尾摆绘制 */

typedef struct {
    float x, y, vx, vy, tx, ty, phase, speed;
    float eat_cd; /* 吃一颗后的咀嚼冷却（秒），期间仍追食但不吞 */
    int dir;
    int w, h;
    uint16_t *spr_r;
    uint16_t *spr_l;
    uint16_t body, belly, fin, patch;
    uint8_t shape, pat;
} fish_t;

void fish_init(fish_t *f, const fish_spec_t *sp, int idx);
void fish_free(fish_t *f);
void fish_step_and_draw(fish_t *f, float dt, int b256);
