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

    add_fin(f, cx, cy, a, b, -0.42f, 0.10f, (float)h * 0.18f, f->fin, ts_dim565(f->fin, 205), 1);
    add_fin(f, cx, cy, a, b, -0.55f, -0.18f, (float)h * 0.12f, f->fin, ts_dim565(f->fin, 205), 0);
    add_pectoral(f, cx + a * 0.12f, cy + b * 0.40f, a * 0.13f, b * 0.34f, 0.35f,
                 ts_dim565(f->fin, 236), ts_dim565(f->fin, 196));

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
    /* 5 条触须：自伞缘垂下，略弯；绘制时触须随行摆动 */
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
        f->cy = (float)f->h * 0.30f;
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

/* ---------- 水母绘制：伞盖脉动 + 触须随行摆动 ---------- */
static void draw_jelly(fish_t *f, int b256)
{
    int w = f->w, h = f->h;
    float s = f->zk;
    float pl = ts_wsinf(f->phase);
    float sx = s * (1.0f + 0.075f * pl);
    float sy = s * (1.0f - 0.055f * pl);
    float Cx = FISH_VP_X + (f->x - FISH_VP_X) * s;
    float Cy = FISH_VP_Y + (f->y - FISH_VP_Y) * s;
    float hw = (float)w * 0.5f * sx + 3.0f;
    float up = f->cy * sy + 3.0f;
    float dn = ((float)(h - 1) - f->cy) * sy + 5.0f;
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
    float inv_sx = 1.0f / sx;
    float inv_sy = 1.0f / sy;
    float fcx = f->cx;
    float fcy = f->cy;
    float tail_len = (float)h - fcy;
    const uint16_t *spr = f->spr_r;
    for (int py = ya; py <= yb; py++) {
        float ly = ((float)py - Cy) * inv_sy;
        float wf = ly / tail_len;
        if (wf < 0.0f) {
            wf = 0.0f;
        } else if (wf > 1.0f) {
            wf = 1.0f;
        }
        float sway = 2.6f * wf * sqrtf(wf) * ts_wsinf(f->phase + (fcy + ly) * 0.16f);
        uint16_t *dst = &ts_fb[(size_t)py * TS_W];
        for (int px = xa; px <= xb; px++) {
            float lx = ((float)px - Cx) * inv_sx;
            int col = (int)(fcx + lx + sway + 64.0f) - 64;
            if ((unsigned)col >= (unsigned)w) {
                continue;
            }
            int row = (int)(fcy + ly + 64.0f) - 64;
            if ((unsigned)row >= (unsigned)h) {
                continue;
            }
            uint16_t c = spr[(size_t)row * w + col];
            if (!c) {
                continue;
            }
            dst[px] = fish_dim(c, b_eff);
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
