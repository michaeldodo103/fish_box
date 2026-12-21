#include "fish.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "tank_scene_internal.h"

static const char *TAG = "tank_fish";

/* 透视中心（远近鱼向此点收拢） */
#define FISH_VP_X 180.0f
#define FISH_VP_Y 170.0f

/* 每种鱼形的运动 / 形变参数 */
typedef struct {
    float bend_k;      /* 脊柱波沿体长总相位（越大波长越短） */
    float bend_amp;    /* 尾尖摆幅（相对鱼高 h） */
    float beat_hz;     /* 尾摆基础频率 */
    float pitch_max;   /* 最大俯仰角（弧度） */
    float flip_dur;    /* 掉头时长（秒） */
    float glide_min, glide_max; /* 滑行时长范围（秒） */
    float burst_min, burst_max; /* 冲刺时长范围（秒） */
} shape_mot_t;

/* 下标与 fish_shape_t 一致：SPINDLE, KOI, OVAL, SLIM, JELLY */
static const shape_mot_t k_mot[] = {
    {4.4f, 0.24f, 1.85f, 0.55f, 0.30f, 0.50f, 1.10f, 1.00f, 2.20f},
    {4.2f, 0.26f, 1.15f, 0.50f, 0.55f, 0.90f, 1.80f, 1.60f, 3.20f},
    {4.6f, 0.22f, 2.20f, 0.55f, 0.28f, 0.45f, 1.00f, 0.90f, 2.00f},
    {4.8f, 0.22f, 2.70f, 0.55f, 0.24f, 0.35f, 0.80f, 0.80f, 1.70f},
    {0.0f, 0.00f, 0.00f, 0.00f, 0.30f, 99.0f, 99.0f, 99.0f, 99.00f},
};

/* 巡游目标点：圆内安全区；y_lo/y_hi 限定鱼的活动水层（占鱼区纵向 0..1） */
static void fish_pick_target(fish_t *f)
{
    float cx = (ts_fish_xmin + ts_fish_xmax) * 0.5f;
    float cy = (ts_fish_ymin + ts_fish_ymax) * 0.5f;
    float rx = (ts_fish_xmax - ts_fish_xmin) * 0.5f;
    float ry = (ts_fish_ymax - ts_fish_ymin) * 0.5f;
    if (f->y_hi > f->y_lo) {
        float y0 = ts_fish_ymin + (ts_fish_ymax - ts_fish_ymin) * f->y_lo;
        float y1 = ts_fish_ymin + (ts_fish_ymax - ts_fish_ymin) * f->y_hi;
        cy = (y0 + y1) * 0.5f;
        ry = (y1 - y0) * 0.5f;
    }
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

/* ---------- 鳍：背鳍/臀鳍（沿椭圆体表外扩）与胸鳍（贴体小椭圆） ---------- */
static void add_fin(fish_t *f, float cx, float cy, float a, float b,
                    float ua, float ub, float hmax, uint16_t col, uint16_t edge, int top)
{
    int w = f->w;
    int h = f->h;
    for (int x = 0; x < w; x++) {
        float u0 = ((float)x - cx) / a;
        if (u0 <= ua || u0 >= ub || u0 <= -0.97f || u0 >= 0.97f) {
            continue;
        }
        float q = (u0 - ua) / (ub - ua);
        float bell = sinf(TS_PI * q);
        if (bell <= 0.06f) {
            continue;
        }
        float surf = b * sqrtf(1.0f - u0 * u0);
        float hh = hmax * bell;
        int ya, yb;
        float yedge;
        if (top) {
            ya = (int)lroundf(cy - surf - hh);
            yb = (int)lroundf(cy - surf) - 1;
            yedge = cy - surf - hh;
        } else {
            ya = (int)lroundf(cy + surf) + 1;
            yb = (int)lroundf(cy + surf + hh);
            yedge = cy + surf + hh;
        }
        if (ya < 0) {
            ya = 0;
        }
        if (yb >= h) {
            yb = h - 1;
        }
        for (int y = ya; y <= yb; y++) {
            uint16_t *p = &f->spr_r[(size_t)y * w + x];
            if (*p) {
                continue; /* 只补在体表之外 */
            }
            uint16_t c = col;
            if (fabsf((float)y - yedge) < 1.3f) {
                c = edge;
            } else if ((x & 3) == 1) {
                c = ts_dim565(col, 228); /* 鳍条 */
            }
            *p = c;
        }
    }
}

static void add_pectoral(fish_t *f, float ex, float ey, float rx, float ry, float tilt,
                         uint16_t col, uint16_t edge)
{
    int w = f->w;
    int h = f->h;
    float ct = cosf(tilt);
    float st = sinf(tilt);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint16_t *p = &f->spr_r[(size_t)y * w + x];
            if (!*p) {
                continue; /* 只画在鱼体上 */
            }
            float dx = (float)x - ex;
            float dy = (float)y - ey;
            float u = (dx * ct + dy * st) / rx;
            float v = (-dx * st + dy * ct) / ry;
            float e = u * u + v * v;
            if (e <= 1.0f) {
                *p = (e > 0.70f) ? edge : col;
            }
        }
    }
}

/* ---------- 纺锤形（热带鱼）：纯色 / 虎皮鱼 / 霓虹脂鲤 ---------- */
static uint16_t spindle_body_color(const fish_t *f, float u, float v, float e)
{
    uint16_t c = f->body;
    switch (f->pat) {
    case FISH_PAT_BARB: {
        /* 虎皮鱼：金黄底 + 4 条黑色竖带 */
        c = (v > 0.32f) ? f->belly : f->body;
        if (v < -0.42f) {
            c = ts_dim565(f->body, 205);
        }
        if (v < 0.34f) {
            static const float bu[4] = {-0.62f, -0.26f, 0.10f, 0.44f};
            for (int i = 0; i < 4; i++) {
                if (fabsf(u - bu[i]) < 0.085f) {
                    c = f->patch;
                    break;
                }
            }
        }
        if (e > 0.86f) {
            c = ts_dim565(c, 200);
        }
        break;
    }
    case FISH_PAT_NEON: {
        /* 霓虹脂鲤：蓝背 + 亮青侧带 + 后半腹红 / 前半腹白 */
        c = f->body;
        if (v < -0.44f) {
            c = ts_dim565(f->body, 190);
        } else if (v > -0.34f && v < 0.10f) {
            c = f->fin; /* 亮青侧带 */
        } else if (v >= 0.10f) {
            c = (u > -0.05f) ? f->patch : f->belly;
        }
        if (e > 0.86f) {
            c = ts_dim565(c, 200);
        }
        break;
    }
    case FISH_PAT_PLAIN:
    default:
        c = f->body;
        if (v < -0.28f) {
            c = ts_dim565(f->body, 176);
        } else if (v > 0.30f) {
            c = f->belly;
        }
        if (e > 0.80f) {
            c = ts_dim565(f->body, 140);
        }
        break;
    }
    return c;
}

static void make_spindle_sprite(fish_t *f)
{
    int w = f->w, h = f->h;
    float cx = (float)w * 0.56f;
    float cy = (float)h * 0.5f;
    float a = (float)w * 0.31f;
    float b = (float)h * 0.36f;
    float tx0 = cx - a * 0.72f;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float u = dx / a;
            float v = dy / b;
            float e = u * u + v * v;
            uint16_t c = 0;
            if (e <= 1.0f) {
                c = spindle_body_color(f, u, v, e);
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

    add_fin(f, cx, cy, a, b, -0.55f, 0.16f, (float)h * 0.15f, f->fin, ts_dim565(f->fin, 195), 1);
    add_fin(f, cx, cy, a, b, -0.52f, -0.14f, (float)h * 0.10f, f->fin, ts_dim565(f->fin, 200), 0);
    add_pectoral(f, cx + a * 0.06f, cy + b * 0.40f, a * 0.20f, b * 0.42f, 0.35f,
                 ts_dim565(f->fin, 238), ts_dim565(f->fin, 198));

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
    case FISH_PAT_BEKKO: {
        /* 别甲：白底 + 偏背部的几块黑斑（避开头部与眼睛） */
        c = (v > 0.46f) ? f->belly : f->body;
        float d1 = (u + 0.48f) / 0.30f, e1 = (v - 0.02f) / 0.55f;
        float d2 = (u - 0.02f) / 0.24f, e2 = (v + 0.10f) / 0.46f;
        float d3 = (u - 0.28f) / 0.22f, e3 = (v - 0.22f) / 0.38f;
        if (v < 0.40f && (d1 * d1 + e1 * e1 < 1.0f || d2 * d2 + e2 * e2 < 1.0f ||
                          d3 * d3 + e3 * e3 < 1.0f)) {
            c = f->patch;
            if (v < -0.35f) {
                c = ts_dim565(c, 232);
            }
        } else if (v < -0.42f) {
            c = ts_dim565(c, 225);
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

    add_fin(f, cx, cy, a, b, -0.62f, 0.20f, (float)h * 0.16f, f->fin, ts_dim565(f->fin, 200), 1);
    add_fin(f, cx, cy, a, b, -0.60f, -0.14f, (float)h * 0.11f, f->fin, ts_dim565(f->fin, 205), 0);
    add_pectoral(f, cx + a * 0.08f, cy + b * 0.40f, a * 0.22f, b * 0.44f, 0.35f,
                 ts_dim565(f->fin, 236), ts_dim565(f->fin, 196));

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
    case FISH_PAT_LION: {
        /* 狮子鱼：奶白底 + 锈红/暗红竖带 */
        c = (v > 0.40f) ? f->belly : f->body;
        if (v < -0.46f) {
            c = ts_dim565(f->body, 210);
        }
        float su = (u + 1.0f) * 2.6f;
        float fr = su - floorf(su);
        if (v < 0.36f && fr < 0.34f) {
            c = (fr > 0.12f && fr < 0.24f) ? f->patch : f->fin;
        }
        break;
    }
    case FISH_PAT_LUMP: {
        /* 圆鳍鱼：蓝灰圆身 + 深色云斑 + 浅腹 */
        c = (v > 0.48f) ? f->belly : ((v > 0.30f) ? ts_dim565(f->belly, 228) : f->body);
        if (v < -0.46f) {
            c = ts_dim565(f->body, 200);
        }
        int hx = (int)((u + 1.2f) * 5.0f);
        int hy = (int)((v + 1.2f) * 4.0f);
        if (v < 0.42f && (ts_hash2(hx + 2, hy + 9) & 3u) == 0u) {
            c = f->patch;
        }
        break;
    }
    case FISH_PAT_FLAT: {
        /* 格陵兰鲽：炭灰扁平身 + 浅灰云斑 + 浅腹 */
        c = f->body;
        if (v < -0.50f) {
            c = ts_dim565(f->body, 185);
        } else if (v > 0.58f) {
            c = f->belly;
        }
        int hx = (int)((u + 1.2f) * 6.0f);
        int hy = (int)((v + 1.2f) * 3.0f);
        uint32_t hh = ts_hash2(hx + 7, hy + 1);
        if (v < 0.52f && (hh & 3u) == 0u) {
            c = f->patch;
        } else if (v < -0.05f && (hh & 7u) == 1u) {
            c = ts_dim565(f->body, 200);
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

    add_fin(f, cx, cy, a, b, -0.52f, 0.28f, (float)h * 0.13f, f->fin, ts_dim565(f->fin, 175), 1);
    add_fin(f, cx, cy, a, b, -0.50f, -0.10f, (float)h * 0.09f, f->fin, ts_dim565(f->fin, 185), 0);
    add_pectoral(f, cx + a * 0.05f, cy + b * 0.36f, a * 0.19f, b * 0.36f, 0.35f,
                 ts_dim565(f->fin, 235), ts_dim565(f->fin, 190));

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
        c = (v > 0.38f) ? f->belly : f->body;
        if (v > 0.18f && v <= 0.38f) {
            c = ts_dim565(f->belly, 224); /* 侧腹淡桃色过渡 */
        }
        if (v < -0.40f) {
            c = ts_dim565(f->body, 185);
        }
        int hx = (int)((u + 1.2f) * 11.0f);
        int hy = (int)((v + 1.2f) * 8.0f);
        uint32_t hh = ts_hash2(hx + 3, hy);
        if (v < 0.24f && (hh & 7u) == 0u) {
            c = f->patch; /* 稀疏橙红点 */
        } else if (v < 0.10f && (hh & 31u) == 5u) {
            c = ts_dim565(f->belly, 232); /* 淡色小斑 */
        }
        break;
    }
    case FISH_PAT_CAPELIN: {
        /* 毛鳞鱼：蓝绿背 + 亮银侧带（随列微闪）+ 白腹 */
        c = (v > 0.34f) ? f->belly : f->body;
        if (v < -0.40f) {
            c = ts_dim565(f->body, 190);
        }
        if (v > -0.12f && v < 0.26f) {
            int hx = (int)((u + 1.2f) * 13.0f);
            c = ((ts_hash2(hx, 7) & 3u) == 0u) ? f->belly : f->patch;
        }
        break;
    }
    case FISH_PAT_BARRACUDA: {
        /* 梭鱼：青灰背 + 银侧 + 白腹 + 暗色横带 */
        c = (v > 0.34f) ? f->belly : f->body;
        if (v < -0.42f) {
            c = ts_dim565(f->body, 185);
        } else if (v > -0.10f && v <= 0.34f) {
            c = f->patch; /* 银色侧腹 */
        }
        if (v < 0.22f && u > -0.62f && u < 0.46f) {
            float bar = (u + 0.62f) * 4.2f;
            if (bar - floorf(bar) < 0.24f) {
                c = (v > 0.12f) ? ts_dim565(c, 205) : ts_dim565(f->body, 170);
            }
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

    add_fin(f, cx, cy, a, b, -0.42f, 0.10f, (float)h * 0.18f, f->fin, ts_dim565(f->fin, 205), 1);
    add_fin(f, cx, cy, a, b, -0.55f, -0.18f, (float)h * 0.12f, f->fin, ts_dim565(f->fin, 205), 0);
    add_pectoral(f, cx + a * 0.12f, cy + b * 0.40f, a * 0.13f, b * 0.34f, 0.35f,
                 ts_dim565(f->fin, 236), ts_dim565(f->fin, 196));

    int ex = (int)(cx + a * 0.60f);
    int ey = (int)(cy - b * 0.14f);
    if (h <= 10) {
        /* 小鱼：1px 亮眼 + 1px 瞳，避免 2x2 占掉半个头 */
        if (ex >= 1 && ex + 1 < w && ey >= 0 && ey < h) {
            f->spr_r[(size_t)ey * w + ex] = 0xF7BE;
            f->spr_r[(size_t)ey * w + ex + 1] = 0x10A2;
            if (ey + 1 < h) {
                f->spr_r[(size_t)(ey + 1) * w + ex] = 0x10A2;
            }
        }
    } else if (ex >= 1 && ex + 2 < w && ey >= 0 && ey + 1 < h) {
        f->spr_r[(size_t)ey * w + ex] = 0xFFFF;
        f->spr_r[(size_t)ey * w + ex + 1] = 0xF7BE;
        f->spr_r[(size_t)(ey + 1) * w + ex] = 0x10A2;
        f->spr_r[(size_t)(ey + 1) * w + ex + 1] = 0x10A2;
    }
}

/* ---------- 水母：伞盖几何常量（与 tools/fish_preview.py 一致） ---------- */
#define J_CY    0.22f   /* 伞盖中心 y / h */
#define J_RX    0.42f   /* 伞盖半宽 / w */
#define J_RY    0.21f   /* 伞盖竖半径 / h */
#define J_RIM   1.10f   /* 伞缘 t 值（cy + J_RIM*ry） */
#define J_HWB   0.26f   /* 伞缘向内收的比例（hw = rx*(1 - J_HWB*t^2)） */
#define J_TENT_EXT 1.35f /* 触须可垂到精灵框下方的延长系数 */

/* RGB565 线性混合：a=0..256 */
static inline uint16_t fish_blend(uint16_t d, uint16_t s, int a)
{
    if (a >= 256) {
        return s;
    }
    if (a <= 0) {
        return d;
    }
    int dr = (d >> 11) & 0x1F;
    int dg = (d >> 5) & 0x3F;
    int db = d & 0x1F;
    int sr = (s >> 11) & 0x1F;
    int sg = (s >> 5) & 0x3F;
    int sb = s & 0x1F;
    int r = dr + (((sr - dr) * a) >> 8);
    int g = dg + (((sg - dg) * a) >> 8);
    int b = db + (((sb - db) * a) >> 8);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* ---------- 水母：圆顶伞盖 + 连续扇贝伞缘（触须在 draw_jelly 中实时绘制） ---------- */
static void make_jelly_sprite(fish_t *f)
{
    int w = f->w, h = f->h;
    float cx = (float)w * 0.5f;
    float cy = (float)h * J_CY;
    float rx = (float)w * J_RX;
    float ry = (float)h * J_RY;
    float rim_y = cy + ry * J_RIM;
    float rim_hw = rx * (1.0f - J_HWB * J_RIM * J_RIM);
    uint16_t edge_top = ts_dim565(f->body, 150);
    uint16_t edge_low = ts_dim565(f->belly, 180);
    float fringe_max = ry * 0.48f;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint16_t c = 0;
            float dx = (float)x - cx;
            float t = ((float)y - cy) / ry;
            if (t <= J_RIM) {
                float hw;
                if (t <= 0.0f) {
                    float q = 1.0f - t * t;
                    hw = (q > 0.0f) ? rx * sqrtf(q) : 0.0f;
                } else {
                    hw = rx * (1.0f - J_HWB * t * t);
                }
                if (fabsf(dx) <= hw) {
                    c = f->body;
                    if (t > 0.62f) {
                        int a = (int)((t - 0.62f) / 0.48f * 256.0f);
                        if (a > 256) {
                            a = 256;
                        }
                        if (a < 0) {
                            a = 0;
                        }
                        c = fish_blend(f->body, f->belly, a);
                    }
                    float hu = (dx + rx * 0.30f) / (rx * 0.32f);
                    float hv = ((float)y - (cy - ry * 0.45f)) / (ry * 0.25f);
                    float he = hu * hu + hv * hv;
                    if (he < 1.0f) {
                        c = (he < 0.45f) ? f->patch : fish_blend(c, f->patch, 120);
                    }
                    if (hw - fabsf(dx) < 1.0f || (float)y - (cy - ry) < 1.0f) {
                        c = (t > 0.30f) ? edge_low : edge_top;
                    }
                }
            } else if ((float)y <= rim_y + fringe_max + 1.0f) {
                float u = dx / rim_hw;
                if (u >= -1.0f && u <= 1.0f) {
                    float sc = fabsf(ts_wsinf(TS_PI * 2.5f * u));
                    float taper = 0.35f + 0.65f * sqrtf(1.0f - u * u);
                    float depth = ry * (0.06f + 0.42f * sc) * taper;
                    if ((float)y - rim_y <= depth) {
                        c = (sc > 0.55f) ? f->belly : ts_dim565(f->belly, 220);
                    }
                }
            }
            f->spr_r[(size_t)y * w + x] = c;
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
    f->y_lo = sp->y_lo;
    f->y_hi = (sp->y_hi > sp->y_lo) ? sp->y_hi : sp->y_lo;
    f->x = 100.0f + ts_frand() * 160.0f;
    f->y = 80.0f + ts_frand() * 150.0f;
    f->vx = ts_frand() * 20.0f - 10.0f;
    f->vy = 0.0f;
    f->phase = ts_frand() * 2.0f * TS_PI;
    f->dir = (idx & 1) ? 1 : -1;
    f->want_dir = f->dir;
    f->turn_from = f->dir;
    f->thrust = 0.65f;
    f->thrusting = 1;
    f->thrust_t = 0.8f + ts_frand() * 1.6f;
    f->zk = 0.86f + ts_frand() * 0.16f;
    f->zt = f->zk;
    f->z_timer = 4.0f + ts_frand() * 9.0f;
    f->tx = 180.0f;
    f->ty = 160.0f;
    fish_pick_target(f);

    if (f->shape == FISH_SHAPE_JELLY) {
        f->cx = (float)f->w * 0.5f;
        f->cy = (float)f->h * J_CY;
    } else {
        float k = (f->shape == FISH_SHAPE_KOI) ? 0.58f
                : (f->shape == FISH_SHAPE_SLIM) ? 0.57f
                : 0.56f;
        f->cx = (float)f->w * k;
        f->cy = (float)f->h * 0.5f;
    }

    size_t bytes = (size_t)f->w * (size_t)f->h * 2;
    f->spr_r = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!f->spr_r) {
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
}

void fish_free(fish_t *f)
{
    if (f->spr_r) {
        heap_caps_free(f->spr_r);
        f->spr_r = NULL;
    }
}

/* 局部内联调暗：避免内层逐像素跨文件调用 ts_dim565 */
static inline uint16_t fish_dim(uint16_t c, int b)
{
    if (b >= 256) {
        return c;
    }
    if (b < 8) {
        b = 8;
    }
    uint32_t r = (uint32_t)((c >> 11) & 0x1F) * (uint32_t)b >> 8;
    uint32_t g = (uint32_t)((c >> 5) & 0x3F) * (uint32_t)b >> 8;
    uint32_t bl = (uint32_t)(c & 0x1F) * (uint32_t)b >> 8;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

/* ---------- 水母触须表：u=伞缘位置(-1..1)、lenf=占可用垂长比例、amp=摆幅(局部px)、ph=相位、thick=口腕 ---------- */
typedef struct {
    float u;
    float lenf;
    float amp;
    float ph;
    uint8_t thick;
} jelly_tent_t;

static const jelly_tent_t k_jelly_tents[] = {
    /* 口腕 3 条（粉白、粗 2px，自伞下中央垂出） */
    {-0.30f, 0.56f, 1.5f, 0.0f, 1},
    {0.02f, 0.68f, 1.7f, 0.6f, 1},
    {0.32f, 0.50f, 1.4f, 1.2f, 1},
    /* 伞缘细触须 6 条（蓝白、1px） */
    {-0.88f, 0.86f, 2.3f, 1.9f, 0},
    {-0.64f, 0.70f, 2.1f, 2.6f, 0},
    {-0.44f, 0.80f, 2.4f, 3.3f, 0},
    {0.44f, 0.74f, 2.2f, 4.0f, 0},
    {0.64f, 0.92f, 2.5f, 4.7f, 0},
    {0.88f, 0.78f, 2.2f, 5.4f, 0},
};

/* ---------- 水母绘制：伞盖脉动 + 锚在伞缘的口腕/触须（先画触须，再由伞盖盖住根部） ---------- */
static void draw_jelly(fish_t *f, int b256)
{
    int w = f->w, h = f->h;
    float s = f->zk;
    float pl = ts_wsinf(f->phase);
    float sx = s * (1.0f + 0.085f * pl);
    float sy = s * (1.0f - 0.060f * pl);
    float Cx = FISH_VP_X + (f->x - FISH_VP_X) * s;
    float Cy = FISH_VP_Y + (f->y - FISH_VP_Y) * s;
    float rx = (float)w * J_RX;
    float ry = (float)h * J_RY;
    float fcx = f->cx;
    float fcy = f->cy;
    float rim_y = fcy + ry * J_RIM;
    float rim_hw = rx * (1.0f - J_HWB * J_RIM * J_RIM);
    float avail = ((float)(h - 1) - rim_y) * J_TENT_EXT;
    float hw = ((float)w * 0.5f + 4.6f) * sx + 2.0f;
    float up = fcy * sy + 3.0f;
    float dn = ((float)(h - 1) - fcy) * sy + 0.36f * ((float)(h - 1) - rim_y) * sy + 5.0f;
    ts_add_rect((int)(Cx - hw) - 1, (int)(Cy - up) - 1,
                (int)(2.0f * hw) + 4, (int)(up + dn) + 4);
    int xa = (int)(Cx - hw);
    int xb = (int)(Cx + hw) + 1;
    int ya = (int)(Cy - up);
    int yb = (int)(Cy + dn) + 1;
    if (xa < 0) {
        xa = 0;
    }
    if (xb >= TS_W) {
        xb = TS_W - 1;
    }
    if (ya < 0) {
        ya = 0;
    }
    if (yb >= TS_H) {
        yb = TS_H - 1;
    }
    if (xa > xb || ya > yb) {
        return;
    }
    int zf = (int)((s - 0.82f) * 416.0f);
    if (zf < 0) {
        zf = 0;
    }
    if (zf > 100) {
        zf = 100;
    }
    int b_eff = (b256 * (84 + zf * 16 / 100)) / 100;

    /* 1) 口腕 / 触须：根在伞缘内侧（被伞盖遮住），横向随行波摆动；游动时整体拖尾前倾 */
    float lean = -f->vx * 0.06f;
    if (lean < -1.8f) {
        lean = -1.8f;
    }
    if (lean > 1.8f) {
        lean = 1.8f;
    }
    int nt = (int)(sizeof(k_jelly_tents) / sizeof(k_jelly_tents[0]));
    for (int k = 0; k < nt; k++) {
        const jelly_tent_t *tt = &k_jelly_tents[k];
        float len_s = tt->lenf * avail * sy;
        if (len_s < 2.0f) {
            continue;
        }
        float root_x = Cx + (tt->u * rim_hw) * sx;
        float root_y = Cy + ((rim_y - 1.0f) - fcy) * sy;
        int r0 = (int)lroundf(root_y);
        int r1 = (int)floorf(root_y + len_s);
        if (r0 < ya) {
            r0 = ya;
        }
        if (r1 > yb) {
            r1 = yb;
        }
        if (r0 > r1) {
            continue;
        }
        float wph = f->phase * 1.5f + tt->ph;
        uint16_t col = fish_dim(tt->thick ? f->belly : f->fin, b_eff);
        float amp = tt->amp * (tt->thick ? 0.70f : 1.0f) * sx;
        for (int py = r0; py <= r1; py++) {
            float t = ((float)py - root_y) / len_s;
            if (t < 0.0f) {
                t = 0.0f;
            } else if (t > 1.0f) {
                t = 1.0f;
            }
            float sway = amp * t * sqrtf(t) * ts_wsinf(wph - 3.2f * t);
            int xi = (int)lroundf(root_x + sway + lean * t * t);
            int a = tt->thick ? (int)(235.0f - 70.0f * t) : (int)(210.0f - 65.0f * t);
            uint16_t *row = &ts_fb[(size_t)py * TS_W];
            if (xi >= xa && xi <= xb) {
                row[xi] = fish_blend(row[xi], col, a);
            }
            if (tt->thick && xi + 1 >= xa && xi + 1 <= xb) {
                float taper = 1.0f - (t - 0.60f) / 0.35f;
                if (t <= 0.60f) {
                    taper = 1.0f;
                }
                if (taper > 0.02f) {
                    row[xi + 1] = fish_blend(row[xi + 1], col, (int)(a * 0.62f * taper));
                }
            }
        }
    }

    /* 2) 伞盖精灵（无横向剪切，随脉动缩放；盖住触须根部） */
    float inv_sx = 1.0f / sx;
    float inv_sy = 1.0f / sy;
    const uint16_t *spr = f->spr_r;
    for (int py = ya; py <= yb; py++) {
        float ly = ((float)py - Cy) * inv_sy;
        int row = (int)floorf(fcy + ly + 0.5f);
        if ((unsigned)row >= (unsigned)h) {
            continue;
        }
        uint16_t *dst = &ts_fb[(size_t)py * TS_W];
        const uint16_t *sp = &spr[(size_t)row * w];
        for (int px = xa; px <= xb; px++) {
            int col = (int)floorf(fcx + ((float)px - Cx) * inv_sx + 0.5f);
            if ((unsigned)col >= (unsigned)w) {
                continue;
            }
            uint16_t c = sp[col];
            if (c) {
                dst[px] = fish_dim(c, b_eff);
            }
        }
    }
}

/* ---------- 鱼体绘制：俯仰旋转 + 脊柱行波 + 转向压扁 + 远近缩放 ---------- */
static void draw_fish_body(fish_t *f, int b256)
{
    const shape_mot_t *m = &k_mot[f->shape];
    int w = f->w, h = f->h;
    const uint16_t *spr = f->spr_r;

    /* 掉头：水平压扁到 0 再镜像展开（鱼侧身转过去的观感） */
    int facing = f->dir;
    float squash = 1.0f;
    if (f->turn_t > 0.0f && f->turn_dur > 0.0f) {
        float pr = 1.0f - f->turn_t / f->turn_dur;
        if (pr < 0.0f) {
            pr = 0.0f;
        }
        if (pr > 1.0f) {
            pr = 1.0f;
        }
        facing = (pr < 0.5f) ? f->turn_from : f->dir;
        squash = fabsf(cosf(TS_PI * pr));
        if (squash < 0.05f) {
            squash = 0.05f;
        }
    }

    float s = f->zk;
    float p = f->pitch;
    float cp = cosf(p);
    float sp = sinf(p);
    float hx = (float)facing * cp;
    float hy = sp;
    float dxn = -(float)facing * sp; /* 鱼腹方向（单位向量） */
    float dyn = cp;
    float Cx = FISH_VP_X + (f->x - FISH_VP_X) * s;
    float Cy = FISH_VP_Y + (f->y - FISH_VP_Y) * s;

    /* 脊柱行波：头端几乎不摆，越靠尾摆幅越大；Q8 定点查表 */
    float amp = (float)h * m->bend_amp * (0.55f + 0.50f * f->thrust);
    if (f->turn_t > 0.0f) {
        amp *= 1.2f;
    }
    int16_t bend_q[64];
    int ncol = (w < 64) ? w : 64;
    for (int c = 0; c < ncol; c++) {
        float u = (float)(w - 1 - c) / (float)(w - 1); /* 头列=0 → 尾列=1 */
        float wgt = u * u * (0.40f + 0.60f * u);
        bend_q[c] = (int16_t)lroundf(amp * wgt * ts_wsinf(f->phase - m->bend_k * u) * 256.0f);
    }

    float ex = fmaxf(f->cx, (float)w - f->cx) * s * squash + 2.5f;
    float ey = fmaxf(f->cy, (float)h - f->cy) * s + amp * s + 2.5f;
    float hw = fabsf(hx) * ex + fabsf(dxn) * ey;
    float hh = fabsf(hy) * ex + fabsf(dyn) * ey;
    ts_add_rect((int)(Cx - hw) - 1, (int)(Cy - hh) - 1,
                (int)(2.0f * hw) + 4, (int)(2.0f * hh) + 4);
    int xa = (int)(Cx - hw);
    int xb = (int)(Cx + hw) + 1;
    int ya = (int)(Cy - hh);
    int yb = (int)(Cy + hh) + 1;
    if (xa < 0) {
        xa = 0;
    }
    if (xb >= TS_W) {
        xb = TS_W - 1;
    }
    if (ya < 0) {
        ya = 0;
    }
    if (yb >= TS_H) {
        yb = TS_H - 1;
    }
    if (xa > xb || ya > yb || w > 64) {
        return;
    }

    /* 逆映射系数：lx = dx*A + dy*B，ly = dx*C + dy*D
     * 预先转成 Q16 定点，内层每像素只做加法与移位（避免逐像素浮点/取整） */
    float inv_body = 1.0f / (s * squash);
    float inv_down = 1.0f / s;
    int32_t A_q = (int32_t)(hx * inv_body * 65536.0f);
    int32_t B_q = (int32_t)(hy * inv_body * 65536.0f);
    int32_t C_q = (int32_t)(dxn * inv_down * 65536.0f);
    int32_t D_q = (int32_t)(dyn * inv_down * 65536.0f);
    int32_t fcx_q = (int32_t)(f->cx * 65536.0f + 0.5f);
    int32_t fcy_q = (int32_t)(f->cy * 65536.0f + 0.5f);
    float dxa = (float)xa - Cx;
    float dya = (float)ya - Cy;
    int32_t lx_row = (int32_t)((dxa * hx + dya * hy) * inv_body * 65536.0f);
    int32_t ly_row = (int32_t)((dxa * dxn + dya * dyn) * inv_down * 65536.0f);
    int zf = (int)((s - 0.82f) * 416.0f);
    if (zf < 0) {
        zf = 0;
    }
    if (zf > 100) {
        zf = 100;
    }
    int b_eff = (b256 * (84 + zf * 16 / 100)) / 100; /* 远鱼略暗：0.84..1.00 */
    for (int py = ya; py <= yb; py++) {
        uint16_t *dst = &ts_fb[(size_t)py * TS_W];
        int32_t lxq = lx_row;
        int32_t lyq = ly_row;
        for (int px = xa; px <= xb; px++) {
            int col = (fcx_q + lxq) >> 16;
            if ((unsigned)col < (unsigned)w) {
                int row = (fcy_q + lyq - ((int32_t)bend_q[col] << 8)) >> 16;
                if ((unsigned)row < (unsigned)h) {
                    uint16_t c = spr[(size_t)row * w + col];
                    if (c) {
                        dst[px] = fish_dim(c, b_eff);
                    }
                }
            }
            lxq += A_q;
            lyq += C_q;
        }
        lx_row += B_q;
        ly_row += D_q;
    }
}

void fish_step_and_draw(fish_t *f, float dt, int b256)
{
    const shape_mot_t *m = &k_mot[f->shape];
    int jelly = (f->shape == FISH_SHAPE_JELLY);

    /* M3：惊鱼优先，其次趋食（水母不参与） */
    float speed_mul = 1.0f;
    float forced_mul = 1.0f;
    int forced = 0;
    if (!jelly && dt > 0.0f) {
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
            forced = 1;
            forced_mul = 2.7f;
        } else {
            float fx, fy;
            if (f->eat_cd > 0.0f) {
                f->eat_cd -= dt;
            }
            if (ts_food_seek(f->x, f->y, &fx, &fy)) {
                f->tx = fx;
                f->ty = fy;
                forced = 1;
                forced_mul = 2.2f;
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

    /* 掉头意图（去抖 0.12s 后触发压扁翻转动画） */
    if (!jelly && f->turn_t <= 0.0f) {
        int want = f->dir;
        if (d > 16.0f && fabsf(dx) > 9.0f) {
            want = (dx > 0.0f) ? 1 : -1;
        }
        if (want != f->dir) {
            f->want_dir_t += dt;
            if (f->want_dir_t >= 0.12f) {
                f->turn_from = f->dir;
                f->dir = want;
                f->turn_t = m->flip_dur;
                f->turn_dur = m->flip_dur;
                f->want_dir_t = 0.0f;
            }
        } else {
            f->want_dir_t = 0.0f;
        }
    }
    if (f->turn_t > 0.0f) {
        f->turn_t -= dt;
        if (f->turn_t < 0.0f) {
            f->turn_t = 0.0f;
        }
    }

    /* 推进节律：冲刺 / 滑行（滑行时速度慢、摆尾轻） */
    if (!jelly && dt > 0.0f) {
        f->thrust_t -= dt;
        if (f->thrust_t <= 0.0f) {
            f->thrusting = !f->thrusting;
            if (f->thrusting) {
                f->thrust_t = m->burst_min + ts_frand() * (m->burst_max - m->burst_min);
            } else {
                f->thrust_t = m->glide_min + ts_frand() * (m->glide_max - m->glide_min);
            }
        }
        float tgt = forced ? 1.0f : (f->thrusting ? 0.92f : 0.18f);
        float kt = dt * 3.2f;
        if (kt > 0.5f) {
            kt = 0.5f;
        }
        f->thrust += (tgt - f->thrust) * kt;
        speed_mul = forced ? forced_mul : (0.72f + 0.46f * f->thrust);
    }
    if (jelly) {
        /* 水母：伞盖收缩时推进、舒张时滑行 */
        speed_mul = 0.55f + 0.75f * (0.5f - 0.5f * ts_wsinf(f->phase));
    }

    float tvx = dx / d * f->speed * speed_mul;
    float tvy = dy / d * f->speed * speed_mul + ts_wsinf(ts_t * 1.15f + f->phase * 0.37f) * 5.0f;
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

    if (dt > 0.0f) {
        if (!jelly) {
            /* 深度缓慢变化：远小近大 + 远鱼略暗 */
            f->z_timer -= dt;
            if (f->z_timer <= 0.0f) {
                f->zt = 0.82f + ts_frand() * 0.24f;
                f->z_timer = 5.0f + ts_frand() * 9.0f;
            }
            float kz = dt * 0.25f;
            if (kz > 0.08f) {
                kz = 0.08f;
            }
            f->zk += (f->zt - f->zk) * kz;

            /* 俯仰：随垂直速度倾斜，转弯时回正 */
            float pt = 0.0f;
            float spd = sqrtf(f->vx * f->vx + f->vy * f->vy);
            if (spd > 4.0f) {
                pt = atan2f(f->vy, fabsf(f->vx) + 8.0f);
                if (pt > m->pitch_max) {
                    pt = m->pitch_max;
                } else if (pt < -m->pitch_max) {
                    pt = -m->pitch_max;
                }
                pt *= spd / (spd + 6.0f);
            }
            if (f->turn_t > 0.0f) {
                pt *= 0.35f;
            }
            float kp = dt * 4.5f;
            if (kp > 0.6f) {
                kp = 0.6f;
            }
            f->pitch += (pt - f->pitch) * kp;
        }
        if (jelly) {
            f->phase += dt * 2.0f;
        } else {
            float fr = 0.65f + 0.55f * f->thrust + (forced ? 0.25f : 0.0f);
            f->phase += dt * 2.0f * TS_PI * m->beat_hz * fr;
        }
    }

    if (!f->spr_r) {
        return;
    }
    if (jelly) {
        draw_jelly(f, b256);
    } else {
        draw_fish_body(f, b256);
    }
}
