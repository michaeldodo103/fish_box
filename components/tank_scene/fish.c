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

/* 深度范围（远→近）：zk 越小越远；M3.9 起扩大纵深并叠加雾化/暗角 */
#define FISH_ZMIN 0.68f
#define FISH_ZMAX 1.16f
/* 纵向透视后的有效深度范围（俯视感：y 越靠下越近，缩放 ×0.92..1.08） */
#define FISH_EZMIN 0.63f
#define FISH_EZMAX 1.23f

/* 有效深度：深度档 × 纵向透视（画面上方更远略小、下方更近略大） */
static inline float fish_depth(const fish_t *f)
{
    return f->zk * (0.92f + 0.16f * (f->y / 360.0f));
}

float fish_sort_depth(const fish_t *f)
{
    return fish_depth(f);
}

/* 屏幕投影：透视缩放 + 虚拟相机漂移视差（近鱼视差更大 → 立体纵深） */
static inline void fish_project(const fish_t *f, float *ox, float *oy)
{
    float s = fish_depth(f);
    float par = 0.30f + (s - FISH_EZMIN) * 2.2f;
    *ox = FISH_VP_X + (f->x - FISH_VP_X) * s + ts_cam_x * par;
    *oy = FISH_VP_Y + (f->y - FISH_VP_Y) * s + ts_cam_y * par;
}

/* 深度着色：远鱼向水体雾色混合 + 远暗近亮；每像素仅一次乘加通道（与旧 dim 同开销）
 * out = (c * (256-fq) + fog * fq) * b / 65536 */
typedef struct {
    int rk, gk, bk;
    int ra, ga, ba;
} fish_shade_t;

static void fish_shade_make(const fish_t *f, int b256, fish_shade_t *sh)
{
    float zn = (fish_depth(f) - FISH_EZMIN) / (FISH_EZMAX - FISH_EZMIN);
    if (zn < 0.0f) {
        zn = 0.0f;
    } else if (zn > 1.0f) {
        zn = 1.0f;
    }
    float gz = 1.0f - zn;
    int fq = (int)(gz * gz * 80.0f) + 1; /* 远鱼最多约 31% 雾，近鱼几乎无雾 */
    int b = (b256 * (80 + (int)(zn * 20.0f))) / 100; /* 0.80..1.0 */
    if (b < 8) {
        b = 8;
    }
    uint16_t fog = ts_fog;
    int fr = (int)((fog >> 11) & 0x1F);
    int fg = (int)((fog >> 5) & 0x3F);
    int fb = (int)(fog & 0x1F);
    int kk = (256 - fq) * b;
    sh->rk = kk;
    sh->gk = kk;
    sh->bk = kk;
    sh->ra = fr * fq * b;
    sh->ga = fg * fq * b;
    sh->ba = fb * fq * b;
}

static inline uint16_t fish_shade(const fish_shade_t *sh, uint16_t c)
{
    uint32_t r = (((uint32_t)((c >> 11) & 0x1F) * (uint32_t)sh->rk) + (uint32_t)sh->ra) >> 16;
    uint32_t g = (((uint32_t)((c >> 5) & 0x3F) * (uint32_t)sh->gk) + (uint32_t)sh->ga) >> 16;
    uint32_t bl = (((uint32_t)(c & 0x1F) * (uint32_t)sh->bk) + (uint32_t)sh->ba) >> 16;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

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

/* ---------- 水域分布：体型余量 / 软半径 / 水层 / 目标点 ---------- */
static float fish_margin(const fish_t *f)
{
    float m = (float)(f->w > f->h ? f->w : f->h);
    return 0.32f * m * fish_depth(f);
}

static float fish_radius(const fish_t *f)
{
    float m = (float)(f->w > f->h ? f->w : f->h);
    return 0.38f * m * fish_depth(f);
}

/* 同群鱼：群首与其跟班，或同一群首下的跟班 */
static bool fish_same_school(const fish_t *a, const fish_t *b)
{
    if (a->school == 2 && b->school == 2 && a->leader == b->leader) {
        return true;
    }
    if (a->school == 1 && b->school == 2 && b->leader == a->idx) {
        return true;
    }
    if (b->school == 1 && a->school == 2 && a->leader == b->idx) {
        return true;
    }
    return false;
}

/* 活动水层（像素）：y_lo/y_hi 占鱼区纵向比例；0/0 为整片水域 */
static void fish_yband(const fish_t *f, float *y0, float *y1)
{
    float span = ts_fish_ymax - ts_fish_ymin;
    if (f->y_hi > f->y_lo) {
        *y0 = ts_fish_ymin + span * f->y_lo;
        *y1 = ts_fish_ymin + span * f->y_hi;
    } else {
        *y0 = ts_fish_ymin;
        *y1 = ts_fish_ymax;
    }
}

/* 在本鱼活动水层内随机采样一个合法水域点 */
static bool fish_sample_band(const fish_t *f, float margin, float *ox, float *oy)
{
    float y0, y1;
    fish_yband(f, &y0, &y1);
    float x0 = ts_fish_xmin + margin;
    float x1 = ts_fish_xmax - margin;
    float ya = y0 + margin;
    float yb = y1 - margin;
    if (x1 <= x0 || yb <= ya) {
        return false;
    }
    for (int t = 0; t < 24; t++) {
        float x = x0 + ts_frand() * (x1 - x0);
        float y = ya + ts_frand() * (yb - ya);
        if (ts_zone_ok(x, y, margin)) {
            *ox = x;
            *oy = y;
            return true;
        }
    }
    return false;
}

/* 巡游目标点：8 个候选里挑离其他鱼（当前位置 + 目的点）最远、且离当前点较远的空位。
 * 只在“水域多边形 ∩ 自身水层”内采样，鱼群因此铺满整片水域而不是聚在画面中心。 */
static void fish_pick_target(fish_t *f)
{
    float margin = fish_margin(f);
    float ri = fish_radius(f);
    float best_sc = -1e9f;
    float bx = (ts_fish_xmin + ts_fish_xmax) * 0.5f;
    float by = (ts_fish_ymin + ts_fish_ymax) * 0.5f;
    bool got = false;
    for (int k = 0; k < 8; k++) {
        float cx, cy;
        if (!fish_sample_band(f, margin, &cx, &cy)) {
            continue;
        }
        float sc = 1e6f;
        if (ts_roster) {
            for (int i = 0; i < ts_roster_n; i++) {
                const fish_t *o = &ts_roster[i];
                if (!o->ready || o == f || (o->school == 2 && o->leader == f->idx)) {
                    continue; /* 自己的跟班跟着走，不占目标位 */
                }
                if (f->school == 2 && fish_same_school(f, o)) {
                    continue;
                }
                float ro = fish_radius(o);
                float dx = cx - o->x;
                float dy = cy - o->y;
                float dv = sqrtf(dx * dx + dy * dy) - (ri + ro);
                if (dv < sc) {
                    sc = dv;
                }
                float ddx = cx - o->tx;
                float ddy = cy - o->ty;
                float dt = 0.85f * (sqrtf(ddx * ddx + ddy * ddy) - (ri + ro));
                if (dt < sc) {
                    sc = dt;
                }
            }
        }
        float sx = cx - f->x;
        float sy = cy - f->y;
        float ds = sqrtf(sx * sx + sy * sy);
        if (ds > 90.0f) {
            ds = 90.0f;
        }
        sc += 0.35f * ds; /* 尽量去远处，避免原地打转 */
        if (!got || sc > best_sc) {
            got = true;
            best_sc = sc;
            bx = cx;
            by = cy;
        }
    }
    f->tx = bx;
    f->ty = by;
}

/* 越界后就近挑一个水层内的安全目标（不再朝画面中心回收），让鱼沿边调头 */
static void fish_inward_target(fish_t *f, float margin)
{
    float best_d = 1e9f;
    float bx = 0.0f, by = 0.0f;
    bool got = false;
    for (int t = 0; t < 12; t++) {
        float x, y;
        if (!fish_sample_band(f, margin, &x, &y)) {
            continue;
        }
        float dx = x - f->x;
        float dy = y - f->y;
        float d = sqrtf(dx * dx + dy * dy);
        if (d > 12.0f && d < best_d) {
            got = true;
            best_d = d;
            bx = x;
            by = y;
        }
    }
    if (got) {
        f->tx = bx;
        f->ty = by;
    } else {
        fish_pick_target(f);
    }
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
    f->idx = (int8_t)idx;
    f->leader = -1;
    f->y_lo = sp->y_lo;
    f->y_hi = (sp->y_hi > sp->y_lo) ? sp->y_hi : sp->y_lo;
    /* 深度分层：黄金分割错开每条鱼的基准远近，避免鱼多时全挤在同一平面 */
    f->z_base = 0.74f + 0.36f * fmodf((float)idx * 0.618034f + 0.17f, 1.0f);
    f->zk = f->z_base;
    f->zt = f->z_base;
    f->phase = ts_frand() * 2.0f * TS_PI;
    f->dir = (idx & 1) ? 1 : -1;
    f->want_dir = f->dir;
    f->turn_from = f->dir;
    f->thrust = 0.65f;
    f->thrusting = 1;
    f->thrust_t = 0.8f + ts_frand() * 1.6f;
    f->z_timer = 4.0f + ts_frand() * 9.0f;

    /* 群游：毛鳞鱼 / 青鳉 同花纹同体型成一伙，第一条为群首，其余排在群首身后 */
    if (sp->pat == FISH_PAT_CAPELIN || sp->pat == FISH_PAT_MEDAKA) {
        int lead = -1;
        int cnt = 0;
        if (ts_roster) {
            for (int i = 0; i < ts_roster_n; i++) {
                const fish_t *o = &ts_roster[i];
                if (!o->ready || o == f || o->shape != sp->shape || o->pat != sp->pat) {
                    continue;
                }
                cnt++;
                lead = (o->school == 1) ? (int)o->idx : (int)o->leader;
            }
        }
        if (lead < 0) {
            f->school = 1;
            f->slot = 0;
        } else {
            f->school = 2;
            f->leader = (int8_t)lead;
            f->slot = (uint8_t)cnt;
        }
    }

    /* 初始位置：跟班排在群首身后；独游鱼用同一套最远点采样，开局就铺满水域 */
    if (f->school == 2 && ts_roster && f->leader >= 0) {
        const fish_t *ld = &ts_roster[f->leader];
        float back = 16.0f + 10.0f * (float)f->slot;
        float side = ((f->slot & 1) ? -1.0f : 1.0f) * (7.0f + 2.0f * (float)((f->slot - 1) / 2));
        f->x = ld->x - (float)ld->dir * back;
        f->y = ld->y + side;
        if (!ts_zone_ok(f->x, f->y, fish_margin(f))) {
            f->x = ld->x;
            f->y = ld->y;
        }
        f->tx = f->x;
        f->ty = f->y;
    } else {
        f->x = 180.0f;
        f->y = 160.0f;
        f->tx = f->x;
        f->ty = f->y;
        fish_pick_target(f);
        f->x = f->tx;
        f->y = f->ty;
        fish_pick_target(f); /* 再挑一个远处的目的地 */
    }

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
    f->ready = 1;
}

void fish_free(fish_t *f)
{
    if (f->spr_r) {
        heap_caps_free(f->spr_r);
        f->spr_r = NULL;
    }
    f->ready = 0;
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
    float s = fish_depth(f);
    float pl = ts_wsinf(f->phase);
    float sx = s * (1.0f + 0.085f * pl);
    float sy = s * (1.0f - 0.060f * pl);
    float Cx, Cy;
    fish_project(f, &Cx, &Cy);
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
    fish_shade_t sh;
    fish_shade_make(f, b256, &sh);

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
        uint16_t col = fish_shade(&sh, tt->thick ? f->belly : f->fin);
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
                dst[px] = fish_shade(&sh, c);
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

    float s = fish_depth(f);
    float p = f->pitch;
    float cp = cosf(p);
    float sp = sinf(p);
    float hx = (float)facing * cp;
    float hy = sp;
    float dxn = -(float)facing * sp; /* 鱼腹方向（单位向量） */
    float dyn = cp;
    float Cx, Cy;
    fish_project(f, &Cx, &Cy);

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
    fish_shade_t sh;
    fish_shade_make(f, b256, &sh);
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
                        dst[px] = fish_shade(&sh, c);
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

/* 鱼体投影：椭圆软阴影（顶光从左上来，影子落在鱼身下方略偏右）
 * 远处小/淡、近处大/实；水母半透明，影子更淡。须在所有鱼之前绘制。 */
void fish_draw_shadow(const fish_t *f)
{
    if (!f->spr_r) {
        return;
    }
    float s = fish_depth(f);
    float Cx, Cy;
    fish_project(f, &Cx, &Cy);
    int jelly = (f->shape == FISH_SHAPE_JELLY);
    float rx = (jelly ? 0.30f : 0.40f) * (float)f->w * s;
    float ry = (jelly ? 0.14f : 0.26f) * (float)f->h * s + 1.2f;
    if (rx < 2.0f) {
        rx = 2.0f;
    }
    if (ry < 1.5f) {
        ry = 1.5f;
    }
    float ox = Cx + (float)f->w * s * 0.06f;
    float oy = Cy + (float)f->h * s * 0.34f + 2.0f;
    int xa = (int)floorf(ox - rx);
    int xb = (int)ceilf(ox + rx);
    int ya = (int)floorf(oy - ry);
    int yb = (int)ceilf(oy + ry);
    if (xb < 0 || yb < 0 || xa > TS_W - 1 || ya > TS_H - 1) {
        return;
    }
    ts_add_rect(xa - 1, ya - 1, xb - xa + 3, yb - ya + 3);
    if (xa < 0) {
        xa = 0;
    }
    if (xb > TS_W - 1) {
        xb = TS_W - 1;
    }
    if (ya < 0) {
        ya = 0;
    }
    if (yb > TS_H - 1) {
        yb = TS_H - 1;
    }
    float zn = (s - FISH_EZMIN) / (FISH_EZMAX - FISH_EZMIN);
    if (zn < 0.0f) {
        zn = 0.0f;
    } else if (zn > 1.0f) {
        zn = 1.0f;
    }
    int amax = (int)(jelly ? (10.0f + 8.0f * zn) : (30.0f + 22.0f * zn)); /* 0..256 */
    int qx = (int)(65536.0f / (rx * rx));
    int qy = (int)(65536.0f / (ry * ry));
    int oxi = (int)lroundf(ox);
    int oyi = (int)lroundf(oy);
    for (int py = ya; py <= yb; py++) {
        int dy = py - oyi;
        int qyb = (dy * dy * qy) >> 8;
        if (qyb >= 256) {
            continue;
        }
        uint16_t *row = &ts_fb[(size_t)py * TS_W];
        for (int px = xa; px <= xb; px++) {
            int dx = px - oxi;
            int q = qyb + ((dx * dx * qx) >> 8);
            if (q >= 256) {
                continue;
            }
            int e = 256 - q;
            int a = ((e * e) >> 8) * amax >> 8; /* 软边：中心最深，向外二次衰减 */
            if (a <= 0) {
                continue;
            }
            int m = 256 - a;
            uint16_t c = row[px];
            uint32_t r = ((uint32_t)((c >> 11) & 0x1F) * (uint32_t)m) >> 8;
            uint32_t g = ((uint32_t)((c >> 5) & 0x3F) * (uint32_t)m) >> 8;
            uint32_t bl = ((uint32_t)(c & 0x1F) * (uint32_t)m) >> 8;
            row[px] = (uint16_t)((r << 11) | (g << 5) | bl);
        }
    }
}

void fish_step_and_draw(fish_t *f, float dt, int b256)
{
    const shape_mot_t *m = &k_mot[f->shape];
    int jelly = (f->shape == FISH_SHAPE_JELLY);

    /* 跟游：目标 = 群首身后槽位（随群首朝向变化）；槽位越界就贴向群首 */
    if (f->school == 2 && ts_roster && f->leader >= 0 && f->leader < ts_roster_n) {
        const fish_t *ld = &ts_roster[f->leader];
        if (ld->ready) {
            float back = 16.0f + 10.0f * (float)f->slot;
            float side = ((f->slot & 1) ? -1.0f : 1.0f) * (7.0f + 2.0f * (float)((f->slot - 1) / 2));
            float tx = ld->x - (float)ld->dir * back;
            float ty = ld->y + side;
            if (!ts_zone_ok(tx, ty, fish_margin(f) * 0.5f)) {
                tx = ld->x;
                ty = ld->y;
            }
            f->tx = tx;
            f->ty = ty;
        }
    }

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
            float esc = 1.0f;
            for (int k = 0; k < 5 && !ts_zone_ok(tx, ty, fish_margin(f)); k++) {
                esc *= 0.5f; /* 逃跑方向撞到水域边界：逐步缩短，不往岸上冲 */
                tx = f->x + ddx / dd * 130.0f * esc;
                ty = f->y + ddy / dd * 130.0f * esc;
            }
            if (ts_zone_ok(tx, ty, 4.0f)) {
                f->tx = tx;
                f->ty = ty;
            }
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
    if (d < 14.0f && !forced && f->school != 2) {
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
    if (f->school == 2) {
        speed_mul *= 1.12f; /* 跟游略快一点，跟得上群首 */
    }

    float tvx = dx / d * f->speed * speed_mul;
    float tvy = dy / d * f->speed * speed_mul + ts_wsinf(ts_t * 1.15f + f->phase * 0.37f) * 5.0f;

    /* 分离转向：靠太近就上下/侧向让开（同群不互斥），力上限与自身速度挂钩 */
    if (!jelly && ts_roster) {
        float ri = fish_radius(f);
        float ax = 0.0f, ay = 0.0f;
        for (int i = 0; i < ts_roster_n; i++) {
            const fish_t *o = &ts_roster[i];
            if (o == f || !o->ready || o->shape == FISH_SHAPE_JELLY) {
                continue;
            }
            if (f->school == 2 && fish_same_school(f, o)) {
                continue;
            }
            float ddx = f->x - o->x;
            float ddy = f->y - o->y;
            float d2 = ddx * ddx + ddy * ddy;
            float md = ri + fish_radius(o) + 8.0f;
            if (d2 >= md * md) {
                continue;
            }
            float dd;
            if (d2 < 1.0f) {
                ddx = (float)(-f->dir);
                ddy = (i & 1) ? 1.0f : -1.0f;
                dd = 1.0f;
            } else {
                dd = sqrtf(d2);
            }
            float w = (md - dd) / md;
            ax += ddx / dd * w * 60.0f;
            ay += ddy / dd * w * 95.0f; /* 纵向让位优先：鱼群更倾向上下错开 */
        }
        float mag = sqrtf(ax * ax + ay * ay);
        float maxa = f->speed * 1.3f;
        if (mag > maxa) {
            ax = ax * maxa / mag;
            ay = ay * maxa / mag;
        }
        if (forced) {
            ax *= 0.35f; /* 追食/惊鱼时让位弱化 */
            ay *= 0.35f;
        }
        tvx += ax;
        tvy += ay;
    }

    float k = dt * 2.6f * (speed_mul > 1.0f ? 1.5f : 1.0f);
    if (k > 0.5f) {
        k = 0.5f;
    }
    f->vx += (tvx - f->vx) * k;
    f->vy += (tvy - f->vy) * k;
    float ox = f->x, oy = f->y;
    f->x += f->vx * dt;
    f->y += f->vy * dt;

    /* 水域边界：沿边滑动（硬约束，不越出水域/水池），再就近挑一个安全目标返回 */
    float mb = fish_margin(f) * 0.45f;
    if (!ts_zone_ok(f->x, f->y, mb)) {
        if (ts_zone_ok(f->x, oy, mb)) {
            f->y = oy;
            f->vy *= -0.25f;
        } else if (ts_zone_ok(ox, f->y, mb)) {
            f->x = ox;
            f->vx *= -0.25f;
        } else {
            f->x = ox;
            f->y = oy;
            f->vx *= 0.4f;
            f->vy *= 0.4f;
        }
        if (f->school != 2) {
            fish_inward_target(f, fish_margin(f));
        }
    }

    if (dt > 0.0f) {
        if (!jelly) {
            /* 深度缓慢变化：远小近大 + 远鱼略暗 */
            f->z_timer -= dt;
            if (f->z_timer <= 0.0f) {
                f->zt = f->z_base + (ts_frand() - 0.5f) * 0.13f; /* 在本鱼深度档附近缓慢起伏 */
                if (f->zt < FISH_ZMIN) {
                    f->zt = FISH_ZMIN;
                } else if (f->zt > FISH_ZMAX) {
                    f->zt = FISH_ZMAX;
                }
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
