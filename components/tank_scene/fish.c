#include "fish.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "tank_scene_internal.h"

static const char *TAG = "tank_fish";

/* 巡游目标点：圆内安全区 */
static void fish_pick_target(fish_t *f)
{
    float cx = (ts_fish_xmin + ts_fish_xmax) * 0.5f;
    float cy = (ts_fish_ymin + ts_fish_ymax) * 0.5f;
    float rx = (ts_fish_xmax - ts_fish_xmin) * 0.5f;
    float ry = (ts_fish_ymax - ts_fish_ymin) * 0.5f;
    for (int tries = 0; tries < 12; tries++) {
        float dx = ts_frand() * 2.0f - 1.0f;
        float dy = ts_frand() * 2.0f - 1.0f;
        if (dx * dx + dy * dy > 1.0f) {
            continue;
        }
        f->tx = cx + dx * rx;
        f->ty = cy + dy * ry;
        return;
    }
    f->tx = cx;
    f->ty = cy;
}

/* ---------- 纺锤形（热带鱼） ---------- */
static void make_spindle_sprite(fish_t *f)
{
    int w = f->w, h = f->h;
    float cx = (float)w * 0.56f;
    float cy = (float)h * 0.5f;
    float a = (float)w * 0.31f;
    float b = (float)h * 0.36f;
    float tx0 = cx - a * 0.72f;
    uint16_t c_back = ts_dim565(f->body, 176);
    uint16_t c_line = ts_dim565(f->body, 140);

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float e = (dx * dx) / (a * a) + (dy * dy) / (b * b);
            uint16_t c = 0;
            if (e <= 1.0f) {
                c = f->body;
                if (dy < -b * 0.28f) {
                    c = c_back;
                } else if (dy > b * 0.30f) {
                    c = f->belly;
                }
                if (e > 0.80f) {
                    c = c_line;
                }
            } else if (x <= (int)tx0) {
                float t = (tx0 - (float)x) / (tx0 > 0.5f ? tx0 : 0.5f);
                float half = (0.07f + 0.36f * t) * (float)h;
                /* 叉尾：尾尖中间开缺口 */
                float notch = (t > 0.50f) ? (t - 0.50f) * 0.62f * (float)h : 0.0f;
                if (fabsf(dy) <= half && fabsf(dy) >= notch) {
                    c = (t > 0.62f) ? ts_dim565(f->fin, 225) : f->fin;
                }
            }
            f->spr_r[(size_t)y * w + x] = c;
        }
    }

    int ex = (int)(cx + a * 0.46f);
    int ey = (int)(cy - b * 0.26f);
    if (ex >= 1 && ex + 2 < w && ey >= 0 && ey + 1 < h) {
        f->spr_r[(size_t)ey * w + ex] = 0xFFFF;
        f->spr_r[(size_t)ey * w + ex + 1] = 0xFFFF;
        f->spr_r[(size_t)(ey + 1) * w + ex] = 0xFFFF;
        f->spr_r[(size_t)(ey + 1) * w + ex + 1] = 0x0841;
        f->spr_r[(size_t)(ey + 1) * w + ex + 2] = 0x0841;
    }
}

/* ---------- 锦鲤：长身 + 花纹 + 大尾 ---------- */
static uint16_t koi_body_color(const fish_t *f, float u, float v)
{
    uint16_t c = f->body;
    switch (f->pat) {
    case FISH_PAT_GOLD:
        if (v > 0.40f) {
            c = f->belly;
        } else if (v < -0.35f) {
            c = ts_dim565(f->body, 215);
        }
        break;
    case FISH_PAT_INK: {
        c = (v > 0.42f) ? f->belly : f->body;
        if (v < -0.45f) {
            c = ts_dim565(c, 200);
        }
        float du = (u + 0.15f) / 0.30f;
        float dv = (v + 0.10f) / 0.45f;
        if (v < 0.25f && du * du + dv * dv < 1.0f) {
            c = f->patch;
        }
        break;
    }
    case FISH_PAT_TANCHO: {
        c = (v > 0.45f) ? f->belly : f->body;
        /* 丹顶：红斑在头顶偏上，避开眼睛（眼睛在 u~0.62, v~-0.16） */
        float du = (u - 0.48f) / 0.28f;
        float dv = (v + 0.58f) / 0.38f;
        if (v < -0.10f && du * du + dv * dv < 1.0f) {
            c = f->patch;
        } else if (v < -0.42f) {
            c = ts_dim565(c, 225);
        }
        break;
    }
    default: { /* FISH_PAT_KOHACU 红白 */
        c = (v > 0.48f) ? f->belly : f->body;
        float d1 = (u + 0.30f) / 0.40f, e1 = (v + 0.18f) / 0.62f;
        float d2 = (u - 0.48f) / 0.28f, e2 = (v + 0.10f) / 0.52f;
        float d3 = (u + 0.78f) / 0.20f, e3 = (v - 0.05f) / 0.40f;
        if (v < 0.42f && (d1 * d1 + e1 * e1 < 1.0f || d2 * d2 + e2 * e2 < 1.0f ||
                          d3 * d3 + e3 * e3 < 1.0f)) {
            c = f->patch;
            if (v < -0.35f) {
                c = ts_dim565(c, 220);
            }
        } else if (v < -0.42f) {
            c = ts_dim565(c, 225);
        }
        break;
    }
    }
    return c;
}

static void make_koi_sprite(fish_t *f)
{
    int w = f->w, h = f->h;
    float cx = (float)w * 0.58f;
    float cy = (float)h * 0.5f;
    float a = (float)w * 0.34f;
    float b = (float)h * 0.32f;
    float tx0 = cx - a * 0.78f;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float u = dx / a;
            float v = dy / b;
            float e = u * u + v * v;
            uint16_t c = 0;
            if (e <= 1.0f) {
                c = koi_body_color(f, u, v);
                if (e > 0.86f) {
                    c = ts_dim565(c, 140); /* 轮廓：浅色底图上也压得住 */
                }
            } else if (x <= (int)tx0) {
                float t = (tx0 - (float)x) / (tx0 > 0.5f ? tx0 : 0.5f);
                float half = (0.06f + 0.46f * t) * (float)h;
                float notch = (t > 0.45f) ? (t - 0.45f) * 0.58f * (float)h : 0.0f;
                if (fabsf(dy) <= half && fabsf(dy) >= notch) {
                    c = (t > 0.55f) ? ts_dim565(f->fin, 230) : f->fin;
                }
            }
            f->spr_r[(size_t)y * w + x] = c;
        }
    }

    /* 眼睛：小 2x2（上白下深） */
    int ex = (int)(cx + a * 0.62f);
    int ey = (int)(cy - b * 0.16f);
    if (ex >= 1 && ex + 2 < w && ey >= 0 && ey + 1 < h) {
        f->spr_r[(size_t)ey * w + ex] = 0xFFFF;
        f->spr_r[(size_t)ey * w + ex + 1] = 0xF7BE;
        f->spr_r[(size_t)(ey + 1) * w + ex] = 0x10A2;
        f->spr_r[(size_t)(ey + 1) * w + ex + 1] = 0x10A2;
    }
}

/* ---------- 圆身礁鱼：小丑鱼 / 蓝吊 / 黄尾笛鲷 ---------- */
static uint16_t oval_body_color(const fish_t *f, float u, float v)
{
    uint16_t c = f->body;
    switch (f->pat) {
    case FISH_PAT_CLOWN: {
        c = (v > 0.32f) ? f->belly : f->body;
        if (v < -0.50f) {
            c = ts_dim565(f->body, 215);
        }
        /* 三条白环带（黑边） */
        static const float bu[3] = {-0.45f, -0.04f, 0.27f};
        for (int i = 0; i < 3; i++) {
            float d = fabsf(u - bu[i]);
            if (d < 0.10f) {
                c = f->patch;
                break;
            }
            if (d < 0.155f) {
                c = 0x10A2;
                break;
            }
        }
        break;
    }
    case FISH_PAT_BLUETANG: {
        c = (v > 0.36f) ? f->belly : f->body;
        if (v < -0.52f) {
            c = ts_dim565(f->body, 200);
        }
        /* 背部深色"调色板"斑块 */
        float du = (u + 0.10f) / 0.52f;
        float dv = (v + 0.16f) / 0.40f;
        if (du * du + dv * dv < 1.0f) {
            c = f->patch;
        }
        break;
    }
    case FISH_PAT_SNAPPER: {
        c = (v > 0.46f) ? f->belly : f->body;
        if (v < -0.40f) {
            c = ts_dim565(f->body, 215);
        }
        /* 黄色纵带 */
        if (fabsf(v - 0.02f) < 0.15f && u > -0.35f) {
            c = f->patch;
        }
        break;
    }
    default:
        c = (v > 0.36f) ? f->belly : f->body;
        break;
    }
    return c;
}

static void make_oval_sprite(fish_t *f)
{
    int w = f->w, h = f->h;
    float cx = (float)w * 0.56f;
    float cy = (float)h * 0.5f;
    float a = (float)w * 0.33f;
    float b = (float)h * 0.37f;
    float tx0 = cx - a * 0.70f;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float u = dx / a;
            float v = dy / b;
            float e = u * u + v * v;
            uint16_t c = 0;
            if (e <= 1.0f) {
                c = oval_body_color(f, u, v);
                if (e > 0.84f) {
                    c = ts_dim565(c, 160);
                }
            } else if (x <= (int)tx0) {
                /* 扇尾：圆头无缺口 */
                float t = (tx0 - (float)x) / (tx0 > 0.5f ? tx0 : 0.5f);
                float half = (0.10f + 0.36f * t) * (float)h;
                if (fabsf(dy) <= half) {
                    c = (t > 0.68f) ? ts_dim565(f->fin, 220) : f->fin;
                }
            }
            f->spr_r[(size_t)y * w + x] = c;
        }
    }
    int ex = (int)(cx + a * 0.56f);
    int ey = (int)(cy - b * 0.18f);
    if (ex >= 1 && ex + 2 < w && ey >= 0 && ey + 1 < h) {
        f->spr_r[(size_t)ey * w + ex] = 0xFFFF;
        f->spr_r[(size_t)ey * w + ex + 1] = 0xF7BE;
        f->spr_r[(size_t)(ey + 1) * w + ex] = 0x10A2;
        f->spr_r[(size_t)(ey + 1) * w + ex + 1] = 0x10A2;
    }
}

/* ---------- 细长小鱼：青鳉 / 鳕鱼 / 北极红点鲑 ---------- */
static uint16_t slim_body_color(const fish_t *f, float u, float v)
{
    uint16_t c;
    switch (f->pat) {
    case FISH_PAT_SPECKLE: {
        c = (v > 0.34f) ? f->belly : f->body;
        if (v < -0.42f) {
            c = ts_dim565(f->body, 205);
        }
        if (fabsf(v - 0.06f) < 0.10f) {
            c = ts_dim565(f->belly, 235); /* 浅色侧线 */
        }
        int hx = (int)((u + 1.2f) * 11.0f);
        int hy = (int)((v + 1.2f) * 7.0f);
        if (v < 0.25f && (ts_hash2(hx, hy) & 7u) == 0u) {
            c = f->patch; /* 褐色斑点 */
        }
        break;
    }
    case FISH_PAT_CHAR: {
        c = (v > 0.30f) ? f->belly : f->body;
        if (v < -0.42f) {
            c = ts_dim565(f->body, 205);
        }
        int hx = (int)((u + 1.2f) * 9.0f);
        int hy = (int)((v + 1.2f) * 6.0f);
        if (v < 0.20f && (ts_hash2(hx + 3, hy) & 3u) == 0u) {
            c = f->patch; /* 橙红点 */
        }
        break;
    }
    case FISH_PAT_MEDAKA: {
        c = (v > 0.22f) ? f->belly : f->body;
        if (v < -0.40f) {
            c = ts_dim565(f->body, 210);
        }
        if (fabsf(v - 0.12f) < 0.10f) {
            c = f->patch; /* 银色纵带 */
        }
        break;
    }
    default:
        c = (v > 0.34f) ? f->belly : f->body;
        break;
    }
    return c;
}

static void make_slim_sprite(fish_t *f)
{
    int w = f->w, h = f->h;
    float cx = (float)w * 0.57f;
    float cy = (float)h * 0.5f;
    float a = (float)w * 0.34f;
    float b = (float)h * 0.30f;
    float tx0 = cx - a * 0.80f;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float u = dx / a;
            float v = dy / b;
            float e = u * u + v * v;
            uint16_t c = 0;
            if (e <= 1.0f) {
                c = slim_body_color(f, u, v);
                if (e > 0.84f) {
                    c = ts_dim565(c, 155);
                }
            } else if (x <= (int)tx0) {
                float t = (tx0 - (float)x) / (tx0 > 0.5f ? tx0 : 0.5f);
                float half = (0.07f + 0.34f * t) * (float)h;
                float notch = (t > 0.55f) ? (t - 0.55f) * 0.42f * (float)h : 0.0f;
                if (fabsf(dy) <= half && fabsf(dy) >= notch) {
                    c = (t > 0.62f) ? ts_dim565(f->fin, 225) : f->fin;
                }
            }
            f->spr_r[(size_t)y * w + x] = c;
        }
    }
    int ex = (int)(cx + a * 0.60f);
    int ey = (int)(cy - b * 0.14f);
    if (ex >= 1 && ex + 2 < w && ey >= 0 && ey + 1 < h) {
        f->spr_r[(size_t)ey * w + ex] = 0xFFFF;
        f->spr_r[(size_t)ey * w + ex + 1] = 0xF7BE;
        f->spr_r[(size_t)(ey + 1) * w + ex] = 0x10A2;
        f->spr_r[(size_t)(ey + 1) * w + ex + 1] = 0x10A2;
    }
}

/* ---------- 水母：半透明伞盖 + 伞裙 + 触须 ---------- */
static void make_jelly_sprite(fish_t *f)
{
    int w = f->w, h = f->h;
    float cx = (float)w * 0.5f;
    float cy = (float)h * 0.30f;
    float rx = (float)w * 0.42f;
    float ry = (float)h * 0.27f;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint16_t c = 0;
            float u = ((float)x - cx) / rx;
            float v = ((float)y - cy) / ry;
            if (v <= 0.05f) {
                float e = u * u + v * v;
                if (e <= 1.0f) {
                    c = f->body;
                    if (e > 0.72f) {
                        c = f->belly; /* 淡粉伞缘 */
                    } else if (v > -0.10f) {
                        c = ts_dim565(f->belly, 232);
                    }
                    if (e < 0.26f && v < -0.25f) {
                        c = f->patch; /* 顶部高光 */
                    }
                }
            } else if (fabsf(u) <= 1.0f && v < 0.26f) {
                /* 伞裙短褶 */
                if ((x & 1) == 0) {
                    c = ts_dim565(f->fin, 235);
                }
            }
            f->spr_r[(size_t)y * w + x] = c;
        }
    }
    /* 5 条触须：自伞缘垂下，略弯；绘制时的列偏移会带来飘动感 */
    for (int k = 0; k < 5; k++) {
        float ux = -0.72f + 0.36f * (float)k;
        float x0 = cx + ux * rx;
        float y0 = cy + ry * (0.86f + 0.06f * (float)(k & 1));
        float len = (float)h - y0 - 1.0f;
        float ph = (float)k * 1.3f;
        uint16_t col = (k & 1) ? f->fin : f->belly;
        for (float s = 0.0f; s < len; s += 0.5f) {
            float f2 = s / len;
            float xx = x0 + ts_wsinf(ph + f2 * 4.2f) * (1.8f * f2);
            int px = (int)lroundf(xx);
            int py = (int)(y0 + s);
            if (px >= 0 && px < w && py >= 0 && py < h) {
                f->spr_r[(size_t)py * w + px] = (f2 > 0.72f) ? ts_dim565(col, 228) : col;
            }
        }
    }
}

void fish_init(fish_t *f, const fish_spec_t *sp, int idx)
{
    memset(f, 0, sizeof(*f));
    f->w = sp->w;
    f->h = sp->h;
    f->speed = sp->speed;
    f->body = sp->body;
    f->belly = sp->belly;
    f->fin = sp->fin;
    f->patch = sp->patch;
    f->shape = sp->shape;
    f->pat = sp->pat;
    f->x = 100.0f + ts_frand() * 160.0f;
    f->y = 80.0f + ts_frand() * 150.0f;
    f->vx = ts_frand() * 20.0f - 10.0f;
    f->vy = 0.0f;
    f->phase = ts_frand() * 2.0f * TS_PI;
    f->dir = (idx & 1) ? 1 : -1;
    f->tx = 180.0f;
    f->ty = 160.0f;
    fish_pick_target(f);

    size_t bytes = (size_t)f->w * (size_t)f->h * 2;
    f->spr_r = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    f->spr_l = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!f->spr_r || !f->spr_l) {
        ESP_LOGE(TAG, "fish sprite alloc failed (%dx%d)", f->w, f->h);
        return;
    }
    memset(f->spr_r, 0, bytes);
    switch (f->shape) {
    case FISH_SHAPE_KOI:
        make_koi_sprite(f);
        break;
    case FISH_SHAPE_OVAL:
        make_oval_sprite(f);
        break;
    case FISH_SHAPE_SLIM:
        make_slim_sprite(f);
        break;
    case FISH_SHAPE_JELLY:
        make_jelly_sprite(f);
        break;
    default:
        make_spindle_sprite(f);
        break;
    }
    /* 镜像成左向 */
    for (int y = 0; y < f->h; y++) {
        for (int x = 0; x < f->w; x++) {
            f->spr_l[(size_t)y * f->w + (f->w - 1 - x)] = f->spr_r[(size_t)y * f->w + x];
        }
    }
}

void fish_free(fish_t *f)
{
    if (f->spr_r) {
        heap_caps_free(f->spr_r);
        f->spr_r = NULL;
    }
    if (f->spr_l) {
        heap_caps_free(f->spr_l);
        f->spr_l = NULL;
    }
}

void fish_step_and_draw(fish_t *f, float dt, int b256)
{
    f->phase += dt * (7.0f + f->speed * 0.06f);

    /* M3：惊鱼优先，其次趋食（水母不参与） */
    float speed_mul = 1.0f;
    bool forced = false; /* 目标由惊鱼/食物接管：到点后不随机改目标 */
    if (f->shape != FISH_SHAPE_JELLY && dt > 0.0f) {
        float sx, sy;
        if (ts_scare_get(&sx, &sy)) {
            float ddx = f->x - sx;
            float ddy = f->y - sy;
            if (ddx * ddx + ddy * ddy < 1.0f) {
                ddx = (f->dir >= 0) ? 1.0f : -1.0f;
                ddy = -0.35f;
            }
            float dd = sqrtf(ddx * ddx + ddy * ddy) + 0.001f;
            float tx = f->x + ddx / dd * 130.0f;
            float ty = f->y + ddy / dd * 130.0f;
            if (tx < ts_fish_xmin) {
                tx = ts_fish_xmin;
            } else if (tx > ts_fish_xmax) {
                tx = ts_fish_xmax;
            }
            if (ty < ts_fish_ymin) {
                ty = ts_fish_ymin;
            } else if (ty > ts_fish_ymax) {
                ty = ts_fish_ymax;
            }
            f->tx = tx;
            f->ty = ty;
            speed_mul = 2.7f;
            forced = true;
        } else {
            float fx, fy;
            if (f->eat_cd > 0.0f) {
                f->eat_cd -= dt;
            }
            if (ts_food_seek(f->x, f->y, &fx, &fy)) {
                f->tx = fx;
                f->ty = fy;
                speed_mul = 2.2f;
                forced = true;
                if (f->eat_cd <= 0.0f && ts_food_eat(f->x, f->y, 9.0f)) {
                    f->eat_cd = 0.60f; /* 一颗一颗吃 */
                }
            }
        }
    }

    float dx = f->tx - f->x;
    float dy = f->ty - f->y;
    float d = sqrtf(dx * dx + dy * dy) + 0.001f;
    if (d < 14.0f && !forced) {
        fish_pick_target(f);
        dx = f->tx - f->x;
        dy = f->ty - f->y;
        d = sqrtf(dx * dx + dy * dy) + 0.001f;
    }
    float tvx = dx / d * f->speed * speed_mul;
    float tvy = dy / d * f->speed * speed_mul + ts_wsinf(ts_t * 1.15f + f->phase * 0.37f) * 7.0f;
    float k = dt * 2.6f * (speed_mul > 1.0f ? 1.5f : 1.0f);
    if (k > 0.5f) {
        k = 0.5f;
    }
    f->vx += (tvx - f->vx) * k;
    f->vy += (tvy - f->vy) * k;
    f->x += f->vx * dt;
    f->y += f->vy * dt;

    /* 软边界：越界就把目标点拉回安全区内 */
    float bcx = (ts_fish_xmin + ts_fish_xmax) * 0.5f;
    float bcy = (ts_fish_ymin + ts_fish_ymax) * 0.5f;
    if (f->x < ts_fish_xmin || f->x > ts_fish_xmax || f->y < ts_fish_ymin || f->y > ts_fish_ymax) {
        fish_pick_target(f);
        f->tx = bcx + (bcx - f->x) * 0.5f;
        f->ty = bcy + (bcy - f->y) * 0.4f;
    }
    if (f->vx > 3.0f) {
        f->dir = 1;
    } else if (f->vx < -3.0f) {
        f->dir = -1;
    }

    if (!f->spr_r || !f->spr_l) {
        return;
    }
    const uint16_t *spr = (f->dir >= 0) ? f->spr_r : f->spr_l;
    int x0 = (int)lroundf(f->x - (float)f->w * 0.5f);
    int y0 = (int)lroundf(f->y - (float)f->h * 0.5f);
    /* 尾摆：按列预先算一次正弦偏移（同一列所有行共用），内层不再调 sinf */
    float amp = 1.7f;
    float freq = 0.42f;
    switch (f->shape) {
    case FISH_SHAPE_KOI:
        amp = 2.3f;
        freq = 0.34f;
        break;
    case FISH_SHAPE_OVAL:
        amp = 1.2f;
        freq = 0.46f;
        break;
    case FISH_SHAPE_SLIM:
        amp = 0.9f;
        freq = 0.52f;
        break;
    case FISH_SHAPE_JELLY:
        amp = 2.0f;
        freq = 0.30f;
        break;
    default:
        break;
    }
    int16_t wave[64];
    for (int xx = 0; xx < f->w && xx < 64; xx++) {
        wave[xx] = (int16_t)lroundf(amp * ts_wsinf(f->phase + (float)xx * freq));
    }
    for (int yy = 0; yy < f->h; yy++) {
        for (int xx = 0; xx < f->w; xx++) {
            uint16_t c = spr[(size_t)yy * f->w + xx];
            if (!c) {
                continue;
            }
            int px = x0 + xx;
            int py = y0 + yy + ((xx < 64) ? wave[xx] : 0);
            ts_put_px(px, py, ts_dim565(c, b256));
        }
    }
    ts_add_rect(x0 - 3, y0 - 4, f->w + 6, f->h + 8);
}
