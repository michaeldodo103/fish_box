#include "gesture.h"

#include <math.h>
#include <string.h>

void gesture_default_cfg(gesture_cfg_t *cfg)
{
    if (!cfg) {
        return;
    }
    cfg->tap_max_dist = 26;
    cfg->lock_dist = 28;
    cfg->commit_dist = 56;
    cfg->axis_ratio_pct = 135;
    cfg->long_ms = 2000;
    cfg->dbl_ms = 320;
    cfg->dbl_dist = 30;
    cfg->rearm_ms = 250;
}

void gesture_init(gesture_t *g, const gesture_cfg_t *cfg)
{
    if (!g) {
        return;
    }
    memset(g, 0, sizeof(*g));
    if (cfg) {
        g->cfg = *cfg;
    } else {
        gesture_default_cfg(&g->cfg);
    }
}

void gesture_reset(gesture_t *g)
{
    if (!g) {
        return;
    }
    g->down = false;
    g->locked = 0;
    g->consumed = true; /* 重新按下前不产生事件，避免跨断点误判 */
    g->max_d2 = 0.0f;
    g->has_last_tap = false;
}

const char *gesture_event_name(gesture_event_t ev)
{
    switch (ev) {
    case GEST_TAP:
        return "tap";
    case GEST_DOUBLE_TAP:
        return "double-tap";
    case GEST_LONG_PRESS:
        return "long-press";
    case GEST_SWIPE_LEFT:
        return "swipe-left";
    case GEST_SWIPE_RIGHT:
        return "swipe-right";
    case GEST_SWIPE_UP:
        return "swipe-up";
    case GEST_SWIPE_DOWN:
        return "swipe-down";
    default:
        return "none";
    }
}

static inline float dist2(float ax, float ay, float bx, float by)
{
    float dx = ax - bx;
    float dy = ay - by;
    return dx * dx + dy * dy;
}

gesture_event_t gesture_feed(gesture_t *g, bool pressed, float x, float y, int64_t now_ms)
{
    if (!g) {
        return GEST_NONE;
    }
    const gesture_cfg_t *c = &g->cfg;

    if (pressed) {
        if (!g->down) {
            /* 新按压开始 */
            g->down = true;
            g->press_ms = now_ms;
            g->x0 = x;
            g->y0 = y;
            g->x = x;
            g->y = y;
            g->max_d2 = 0.0f;
            g->locked = 0;
            g->consumed = false;
            /* 滑动刚触发后的短暂冷却：吞掉紧接着的重启/抖动按压，直到抬起 */
            if (g->last_swipe_ms && now_ms - g->last_swipe_ms < c->rearm_ms) {
                g->consumed = true;
            }
            return GEST_NONE;
        }

        /* 持续按压：更新坐标与最大位移 */
        g->x = x;
        g->y = y;
        float d2 = dist2(x, y, g->x0, g->y0);
        if (d2 > g->max_d2) {
            g->max_d2 = d2;
        }
        if (g->consumed) {
            return GEST_NONE;
        }

        float dx = x - g->x0;
        float dy = y - g->y0;
        float adx = fabsf(dx);
        float ady = fabsf(dy);

        if (g->locked == 0) {
            float ratio = (float)c->axis_ratio_pct * 0.01f;
            if (adx >= (float)c->lock_dist && adx >= ady * ratio) {
                g->locked = 1;
            } else if (ady >= (float)c->lock_dist && ady >= adx * ratio) {
                g->locked = 2;
            }
        }
        if (g->locked == 1 && adx >= (float)c->commit_dist) {
            g->consumed = true;
            g->last_swipe_ms = now_ms;
            return (dx < 0.0f) ? GEST_SWIPE_LEFT : GEST_SWIPE_RIGHT;
        }
        if (g->locked == 2 && ady >= (float)c->commit_dist) {
            g->consumed = true;
            g->last_swipe_ms = now_ms;
            return (dy < 0.0f) ? GEST_SWIPE_UP : GEST_SWIPE_DOWN;
        }
        return GEST_NONE;
    }

    /* 抬起 / 释放 */
    if (!g->down) {
        return GEST_NONE;
    }
    g->down = false;
    g->x = x;
    g->y = y;
    if (g->consumed) {
        g->locked = 0;
        g->has_last_tap = false;
        return GEST_NONE;
    }
    g->locked = 0;

    float tap_max2 = (float)c->tap_max_dist * (float)c->tap_max_dist;
    if (g->max_d2 >= tap_max2) {
        /* 移动超出点按容差但没锁定/未达切换阈值：忽略，且打断双击链 */
        g->has_last_tap = false;
        return GEST_NONE;
    }
    int64_t dur = now_ms - g->press_ms;
    if (dur >= (int64_t)c->long_ms) {
        g->has_last_tap = false;
        return GEST_LONG_PRESS;
    }
    /* 点按 / 双击 */
    if (g->has_last_tap && (now_ms - g->last_tap_ms) <= (int64_t)c->dbl_ms &&
        dist2(x, y, g->last_tap_x, g->last_tap_y) <= (float)c->dbl_dist * (float)c->dbl_dist) {
        g->has_last_tap = false;
        return GEST_DOUBLE_TAP;
    }
    g->has_last_tap = true;
    g->last_tap_ms = now_ms;
    g->last_tap_x = x;
    g->last_tap_y = y;
    return GEST_TAP;
}
