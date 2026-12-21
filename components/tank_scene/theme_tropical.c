#include <math.h>
#include <string.h>

#include "tank_scene_internal.h"
#include "tank_theme.h"

/* 热带主题（theme 0）：原 M2 场景原样迁移 —— 蓝绿渐变水体 + 暗丘 + 沙床 + 9 水草 */

#define N_WEEDS 9

typedef struct {
    float bx, h, amp, phase;
} weed_t;

static weed_t s_weeds[N_WEEDS];

static inline int sand_top(int x)
{
    return 292 + (int)(8.5f * sinf((float)x * 0.021f) + 4.5f * sinf((float)x * 0.055f + 1.7f));
}

static void fill_ellipse_bg(int cx, int cy, int rx, int ry, uint16_t color)
{
    int y0 = ts_imax(cy - ry, 0);
    int y1 = ts_imin(cy + ry, TS_H - 1);
    for (int y = y0; y <= y1; y++) {
        float dy = (float)(y - cy) / (float)ry;
        float lim = 1.0f - dy * dy;
        if (lim <= 0.0f) {
            continue;
        }
        int hw = (int)((float)rx * sqrtf(lim));
        int xa = ts_imax(cx - hw, 0);
        int xb = ts_imin(cx + hw, TS_W - 1);
        uint16_t *row = &ts_bg[(size_t)y * TS_W];
        for (int x = xa; x <= xb; x++) {
            row[x] = color;
        }
    }
}

static void tropical_build_bg(int lvl)
{
    float bf = (float)lvl / 31.0f; /* 0.32..1.0，与 b_of_tod 的量纲一致 */

    /* 顶部（水面）→ 底部（深处） */
    float tr = 6 + (22 - 6) * bf;
    float tg = 34 + (148 - 34) * bf;
    float tb = 62 + (178 - 62) * bf;
    float br = 2 + (6 - 2) * bf;
    float bgc = 12 + (48 - 12) * bf;
    float bb = 28 + (92 - 28) * bf;

    for (int y = 0; y < TS_H; y++) {
        float t = (float)y / (float)(TS_H - 1);
        float r = tr + (br - tr) * t;
        float g = tg + (bgc - tg) * t;
        float bl = tb + (bb - tb) * t;
        if (y < 18) { /* 水面反光带 */
            float k = (1.0f - (float)y / 18.0f) * 0.30f * (0.4f + 0.6f * bf);
            r += (255.0f - r) * k;
            g += (255.0f - g) * k;
            bl += (255.0f - bl) * k;
        }
        uint16_t c = ts_rgb565i((int)r, (int)g, (int)bl);
        uint32_t c2 = ((uint32_t)c << 16) | (uint32_t)c;
        uint32_t *d = (uint32_t *)&ts_bg[(size_t)y * TS_W];
        for (int x = 0; x < TS_W / 2; x++) {
            d[x] = c2;
        }
    }

    /* 远景暗丘（水下岩石剪影） */
    uint16_t hill1 = ts_rgb565i((int)(5 + 6 * bf), (int)(24 + 30 * bf), (int)(44 + 36 * bf));
    uint16_t hill2 = ts_rgb565i((int)(4 + 4 * bf), (int)(20 + 24 * bf), (int)(38 + 30 * bf));
    fill_ellipse_bg(58, 338, 92, 92, hill1);
    fill_ellipse_bg(310, 346, 78, 74, hill2);

    /* 沙床 */
    uint16_t sc_base = ts_rgb565i((int)(196 * bf), (int)(170 * bf), (int)(120 * bf));
    uint16_t sc_dark = ts_rgb565i((int)(150 * bf), (int)(126 * bf), (int)(84 * bf));
    uint16_t sc_hi = ts_rgb565i((int)(228 * bf), (int)(206 * bf), (int)(160 * bf));
    for (int x = 0; x < TS_W; x++) {
        int y0 = sand_top(x);
        for (int y = y0; y < TS_H; y++) {
            uint32_t hv = ts_hash2(x, y);
            uint16_t c = sc_base;
            if ((hv & 7u) == 0u) {
                c = sc_dark;
            } else if ((hv & 15u) == 5u) {
                c = sc_hi;
            }
            ts_bg[(size_t)y * TS_W + x] = c;
        }
    }
}

static void tropical_init(void)
{
    for (int i = 0; i < N_WEEDS; i++) {
        weed_t *wd = &s_weeds[i];
        wd->bx = 54.0f + (float)i * 30.0f + (ts_frand() - 0.5f) * 14.0f;
        wd->h = 62.0f + ts_frand() * 68.0f;
        wd->amp = 6.0f + ts_frand() * 9.0f;
        wd->phase = ts_frand() * 2.0f * TS_PI;
    }
}

static void tropical_draw_weeds(int b256)
{
    uint16_t c_dark = ts_dim565(ts_rgb565i(20, 98, 54), b256);
    uint16_t c_mid = ts_dim565(ts_rgb565i(38, 146, 76), b256);
    uint16_t c_lit = ts_dim565(ts_rgb565i(104, 208, 116), b256);

    for (int w = 0; w < N_WEEDS; w++) {
        const weed_t *wd = &s_weeds[w];
        int base_y = sand_top((int)wd->bx) + 5;
        int n = (int)wd->h;
        int minx = 9999, maxx = -9999;
        int parity = (int)(wd->phase * 4.0f);
        for (int i = 0; i <= n; i++) {
            float f = (float)i / (float)n;
            float bend = wd->amp * f * f;
            float ang = ts_t * 1.35f + wd->phase + f * 2.1f;
            int px = (int)lroundf(wd->bx + ts_wsinf(ang) * bend);
            int py = base_y - i;
            if (px < minx) {
                minx = px;
            }
            if (px > maxx) {
                maxx = px;
            }
            uint16_t c = (f < 0.35f) ? c_dark : ((f < 0.78f) ? c_mid : c_lit);
            ts_put_px(px, py, c);
            ts_put_px(px + 1, py, c);
            if (f < 0.88f) {
                ts_put_px(px - 1, py, c_dark);
                ts_put_px(px + 2, py, c_dark);
            }
            /* 叶片（两侧交替，向外伸出 5px，带高光边） */
            if (f > 0.20f && (i % 10) == 6) {
                int side = ((parity + i / 10) & 1) ? 1 : -1;
                for (int k = 1; k <= 5; k++) {
                    int lx = px + side * (1 + k);
                    int ly = py - (k >> 1);
                    ts_put_px(lx, ly, c_lit);
                    ts_put_px(lx, ly + 1, c_mid);
                    ts_put_px(lx, ly + 2, c_dark);
                }
            }
        }
        int rx0 = minx - 6;
        int rw = (maxx - minx) + 13;
        ts_add_rect(rx0, base_y - n - 3, rw, n + 6);
    }
}

static float tropical_bubble_floor(float x)
{
    return (float)sand_top((int)x) - 2.0f;
}

static const fish_spec_t k_tropical_fish[] = {
    /* 橙红大（纯色纺锤） */
    {42, 22, 30.0f, 0xF9A2, 0xFE8C, 0xF2C3, 0, FISH_SHAPE_SPINDLE, FISH_PAT_PLAIN, 0.25f, 0.85f},
    /* 虎皮鱼：金黄底 + 黑竖带（原黄色小） */
    {28, 15, 46.0f, TS_RGB(250, 214, 78), TS_RGB(255, 240, 190), TS_RGB(244, 136, 66), TS_RGB(30, 28, 34),
     FISH_SHAPE_SPINDLE, FISH_PAT_BARB, 0.10f, 0.60f},
    /* 霓虹脂鲤：蓝背 + 亮青侧带 + 后半腹红（原蓝色中） */
    {34, 18, 38.0f, TS_RGB(28, 96, 200), TS_RGB(236, 244, 250), TS_RGB(110, 228, 250), TS_RGB(250, 72, 58),
     FISH_SHAPE_SPINDLE, FISH_PAT_NEON, 0.20f, 0.70f},
    /* 粉色中（纯色纺锤） */
    {32, 17, 34.0f, 0xF906, 0xFE9A, 0xF126, 0, FISH_SHAPE_SPINDLE, FISH_PAT_PLAIN, 0.20f, 0.80f},
    /* 青绿小（纯色纺锤） */
    {26, 14, 52.0f, 0x1DCB, 0xAF77, 0x10C9, 0, FISH_SHAPE_SPINDLE, FISH_PAT_PLAIN, 0.08f, 0.55f},
};

/* M3.10 前景遮挡：左下/右下海带剪影（近景视差 + 柔边 + 左侧受光边），色随昼夜调暗 */
static void tropical_draw_fg(int b256)
{
    int dk = 82 + (b256 * 18) / 256; /* 昼夜 82..100% */
    uint16_t c0 = ts_dim565(ts_rgb565i(6, 34, 32), b256);
    uint16_t c1 = ts_dim565(ts_rgb565i(30, 92, 64), b256);
    uint16_t rim = ts_dim565(ts_rgb565i(96, 176, 128), b256);
    ts_fg_blade(64.0f, 336.0f, 148.0f, 9.5f, -15.0f, 7.6f, 0.9f, 0.3f, 2.4f, c0, c1, 220 * dk / 100, 0.34f, rim);
    ts_fg_blade(83.0f, 343.0f, 114.0f, 8.5f, 11.0f, 6.2f, 0.9f, 1.9f, 2.4f, c0, c1, 208 * dk / 100, 0.30f, rim);
    ts_fg_blade(307.0f, 334.0f, 82.0f, 7.5f, -11.0f, 5.2f, 0.9f, 0.9f, 2.4f, c0, c1, 202 * dk / 100, 0.28f, rim);
    ts_fg_blade(323.0f, 324.0f, 56.0f, 6.5f, -7.0f, 4.0f, 0.9f, 2.4f, 2.4f, c0, c1, 180 * dk / 100, 0.24f, rim);
}

const theme_desc_t k_theme_tropical = {
    .id = "tropical",
    .name = "热带",
    .bg_asset = NULL,
    .build_bg = tropical_build_bg,
    .init = tropical_init,
    .draw_plants = tropical_draw_weeds,
    .bubble_floor = tropical_bubble_floor,
    .fish = k_tropical_fish,
    .n_fish = (int)(sizeof(k_tropical_fish) / sizeof(k_tropical_fish[0])),
    .n_bubbles = 14,
    .n_plants = N_WEEDS,
    /* 整片水体（圆形屏可见区，ts_zone_ok 再按圆裁剪），底部避开沙床；无多边形 */
    .fish_xmin = 28.0f,
    .fish_xmax = 332.0f,
    .fish_ymin = 28.0f,
    .fish_ymax = 290.0f,
    .fish_zone = NULL,
    .fish_zone_n = 0,
    /* 立体感：青绿水体雾、强舷窗暗角、明显焦散光斑与顶光光柱 */
    .fog = TS_RGB(36, 122, 150),
    .glass = 85,
    .caustic = 78,
    .rays = 65,
    .draw_fg = tropical_draw_fg,
    .ripple = 100,
};
