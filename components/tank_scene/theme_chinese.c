#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "tank_assets.h"
#include "tank_scene_internal.h"
#include "tank_theme.h"

/* 中式主题（theme 1）：水墨底图（assets: zh_bg，程序化兜底）+ 锦鲤 + 竹 + 荷 + 夜灯 */

static const char *TAG = "theme_chinese";

/* 夜间灯笼暖光位置（按 zh_bg 构图调参：右侧亭子两盏灯笼 (267,169)/(296,168) + 水面倒影） */
#define ZH_GLOW1_X 281
#define ZH_GLOW1_Y 168
#define ZH_GLOW1_R 46
#define ZH_GLOW2_X 281
#define ZH_GLOW2_Y 224
#define ZH_GLOW2_R 24

static bool s_fallback_warned;

static inline int lvl_to_b256(int lvl)
{
    int v = (int)((0.32f + 0.68f * (float)lvl / 31.0f) * 256.0f + 0.5f);
    return v > 256 ? 256 : v;
}

static inline uint16_t blend565(uint16_t a, uint16_t b, int k)
{
    /* k: 0..256，向 b 混合的权重 */
    int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
    int br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
    ar += ((br - ar) * k) >> 8;
    ag += ((bg - ag) * k) >> 8;
    ab += ((bb - ab) * k) >> 8;
    return (uint16_t)((ar << 11) | (ag << 5) | ab);
}

/* 素材缺失时的程序化水墨兜底：青绿宣纸底 + 远山 + 月 + 墨岸 */
static void build_fallback(int lvl)
{
    int b256 = lvl_to_b256(lvl);
    for (int y = 0; y < TS_H; y++) {
        float t = (float)y / (float)(TS_H - 1);
        int r = (int)(196 + (84 - 196) * t);
        int g = (int)(210 + (122 - 210) * t);
        int bl = (int)(192 + (116 - 192) * t);
        uint16_t c = ts_dim565(ts_rgb565i(r, g, bl), b256);
        uint16_t *row = &ts_bg[(size_t)y * TS_W];
        for (int x = 0; x < TS_W; x++) {
            row[x] = c;
        }
    }

    /* 月 + 柔光晕 */
    uint16_t moon = ts_rgb565i(236, 228, 200);
    for (int y = 50; y <= 130; y++) {
        for (int x = 64; x <= 144; x++) {
            float d = sqrtf((float)(x - 104) * (float)(x - 104) + (float)(y - 90) * (float)(y - 90));
            if (d <= 24.0f) {
                ts_bg[(size_t)y * TS_W + x] = ts_dim565(moon, b256);
            } else if (d <= 36.0f) {
                int k = (int)((36.0f - d) / 12.0f * 110.0f);
                ts_bg[(size_t)y * TS_W + x] = blend565(ts_bg[(size_t)y * TS_W + x], ts_dim565(moon, b256), k);
            }
        }
    }

    /* 远山 / 近山 / 墨岸 */
    uint16_t ink_far = ts_dim565(ts_rgb565i(64, 92, 96), b256);
    uint16_t ink_near = ts_dim565(ts_rgb565i(34, 58, 64), b256);
    uint16_t ink_bank = ts_dim565(ts_rgb565i(18, 34, 38), b256);
    for (int x = 0; x < TS_W; x++) {
        int far_y = 236 - (int)(30.0f * sinf((float)x * 0.021f + 0.6f) + 14.0f * sinf((float)x * 0.049f + 2.0f));
        int near_y = 266 - (int)(20.0f * sinf((float)x * 0.017f + 2.3f) + 10.0f * sinf((float)x * 0.043f + 0.2f));
        int bank_y = 318 + (int)(8.0f * sinf((float)x * 0.028f + 1.2f) + 4.0f * sinf((float)x * 0.061f));
        for (int y = ts_imax(far_y, 0); y < TS_H; y++) {
            uint16_t *p = &ts_bg[(size_t)y * TS_W + x];
            *p = blend565(*p, ink_far, 90);
            if (y >= near_y) {
                *p = blend565(*p, ink_near, 140);
            }
            if (y >= bank_y) {
                *p = blend565(*p, ink_bank, 235);
            }
        }
    }
}

static void add_glow(int cx, int cy, int r, float k)
{
    int y0 = ts_imax(cy - r, 0);
    int y1 = ts_imin(cy + r, TS_H - 1);
    int x0 = ts_imax(cx - r, 0);
    int x1 = ts_imin(cx + r, TS_W - 1);
    float rf = (float)r;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            float dx = (float)(x - cx);
            float dy = (float)(y - cy);
            float d2 = dx * dx + dy * dy;
            if (d2 >= rf * rf) {
                continue;
            }
            float f = 1.0f - sqrtf(d2) / rf;
            float kk = f * f * k;
            uint16_t c = ts_bg[(size_t)y * TS_W + x];
            int r0 = (c >> 11) & 0x1F;
            int g0 = (c >> 5) & 0x3F;
            int b0 = c & 0x1F;
            int nr = r0 + (int)(16.0f * kk);
            int ng = g0 + (int)(11.0f * kk);
            int nb = b0 + (int)(3.0f * kk);
            if (nr > 31) nr = 31;
            if (ng > 63) ng = 63;
            if (nb > 31) nb = 31;
            ts_bg[(size_t)y * TS_W + x] = (uint16_t)((nr << 11) | (ng << 5) | nb);
        }
    }
}

static void chinese_build_bg(int lvl)
{
    int b256 = lvl_to_b256(lvl);
    int w = 0, h = 0;
    const uint16_t *img = ta_map("zh_bg", &w, &h);
    if (img && w == TS_W && h == TS_H) {
        if (b256 >= 256) {
            memcpy(ts_bg, img, (size_t)TS_W * TS_H * 2);
        } else {
            const uint16_t *s = img;
            uint16_t *d = ts_bg;
            for (size_t i = 0; i < (size_t)TS_W * TS_H; i++) {
                d[i] = ts_dim565(s[i], b256);
            }
        }
    } else {
        if (!s_fallback_warned) {
            s_fallback_warned = true;
            ESP_LOGW(TAG, "asset 'zh_bg' unavailable, using procedural ink-wash fallback");
        }
        build_fallback(lvl);
    }

    /* 夜间灯笼暖光：只在偏暗档位叠加 */
    if (b256 < 200) {
        float k = (float)(200 - b256) / 100.0f;
        if (k > 1.0f) {
            k = 1.0f;
        }
        add_glow(ZH_GLOW1_X, ZH_GLOW1_Y, ZH_GLOW1_R, k * 0.95f);
        add_glow(ZH_GLOW2_X, ZH_GLOW2_Y, ZH_GLOW2_R, k * 0.8f);
    }
}

/* ---------- 竹（2 根，右侧，随水势轻摆） ---------- */
#define N_BAMBOO 2

typedef struct {
    float bx, h, amp, phase;
} bamboo_t;

static bamboo_t s_bam[N_BAMBOO];

/* ---------- 荷（3 片浮叶） ---------- */
#define N_LOTUS 3

typedef struct {
    float bx, by, rx, ry, phase;
} lotus_t;

static lotus_t s_lotus[N_LOTUS];

static void chinese_init(void)
{
    for (int i = 0; i < N_BAMBOO; i++) {
        bamboo_t *b = &s_bam[i];
        /* 靠右缘：避开亭子（x 260..312）且贴上圆边做前景框景 */
        b->bx = (i == 0) ? 320.0f + ts_frand() * 5.0f : 336.0f + ts_frand() * 4.0f;
        b->h = (i == 0) ? 170.0f + ts_frand() * 26.0f : 138.0f + ts_frand() * 22.0f;
        b->amp = 5.0f + ts_frand() * 3.0f;
        b->phase = ts_frand() * 2.0f * TS_PI;
    }
    s_lotus[0].bx = 116.0f;
    s_lotus[0].by = 300.0f;
    s_lotus[0].rx = 24.0f;
    s_lotus[0].ry = 7.0f;
    s_lotus[0].phase = ts_frand() * 2.0f * TS_PI;
    s_lotus[1].bx = 236.0f;
    s_lotus[1].by = 304.0f;
    s_lotus[1].rx = 19.0f;
    s_lotus[1].ry = 6.0f;
    s_lotus[1].phase = ts_frand() * 2.0f * TS_PI;
    s_lotus[2].bx = 172.0f;
    s_lotus[2].by = 320.0f;
    s_lotus[2].rx = 27.0f;
    s_lotus[2].ry = 8.0f;
    s_lotus[2].phase = ts_frand() * 2.0f * TS_PI;
}

static void draw_bamboo(int b256)
{
    uint16_t c_dark = ts_dim565(ts_rgb565i(30, 62, 44), b256);
    uint16_t c_mid = ts_dim565(ts_rgb565i(52, 90, 56), b256);
    uint16_t c_node = ts_dim565(ts_rgb565i(104, 132, 82), b256);
    uint16_t c_lit = ts_dim565(ts_rgb565i(88, 126, 74), b256);
    uint16_t c_leaf = ts_dim565(ts_rgb565i(44, 84, 50), b256);
    const int base_y = 332;

    for (int s = 0; s < N_BAMBOO; s++) {
        const bamboo_t *b = &s_bam[s];
        int n = (int)b->h;
        int minx = 9999, maxx = -9999;
        for (int i = 0; i <= n; i++) {
            float f = (float)i / (float)n;
            float bend = b->amp * f * f;
            int px = (int)lroundf(b->bx + ts_wsinf(ts_t * 0.75f + b->phase + f * 1.2f) * bend);
            int py = base_y - i;
            if (px < minx) {
                minx = px;
            }
            if (px > maxx) {
                maxx = px;
            }
            bool node = (i > 0 && (i % 26) == 0);
            uint16_t c = node ? c_node : c_mid;
            ts_put_px(px - 1, py, c_dark);
            ts_put_px(px, py, c);
            ts_put_px(px + 1, py, c_mid);
            if (node) {
                ts_put_px(px - 2, py, c_node);
                ts_put_px(px + 2, py, c_node);
            }
            /* 竹叶：每 30px 一节，两侧交替，斜向上 */
            if (f > 0.35f && (i % 30) == 12) {
                int side = (((i / 30) + s) & 1) ? 1 : -1;
                for (int k = 1; k <= 7; k++) {
                    int lx = px + side * (1 + k);
                    int ly = py - (k * 2) / 3;
                    ts_put_px(lx, ly, (k < 4) ? c_lit : c_leaf);
                    if (k < 5) {
                        ts_put_px(lx, ly + 1, c_leaf);
                    }
                    if (k < 3) {
                        ts_put_px(lx, ly - 1, c_lit);
                    }
                }
            }
        }
        ts_add_rect(minx - 12, base_y - n - 16, (maxx - minx) + 26, n + 22);
    }
}

static void draw_lotus(int b256)
{
    uint16_t c_dark = ts_dim565(ts_rgb565i(26, 74, 50), b256);
    uint16_t c_mid = ts_dim565(ts_rgb565i(44, 104, 66), b256);
    uint16_t c_lit = ts_dim565(ts_rgb565i(80, 136, 84), b256);

    for (int p = 0; p < N_LOTUS; p++) {
        const lotus_t *lt = &s_lotus[p];
        int cx = (int)lroundf(lt->bx + ts_wsinf(ts_t * 1.05f + lt->phase) * 2.5f);
        int cy = (int)lroundf(lt->by + ts_wsinf(ts_t * 0.85f + lt->phase * 1.7f) * 1.2f);
        int rx = (int)lt->rx;
        int ry = (int)lt->ry;
        for (int yy = -ry; yy <= ry; yy++) {
            for (int xx = -rx; xx <= rx; xx++) {
                float nx = (float)xx / (float)rx;
                float ny = (float)yy / (float)ry;
                float d = nx * nx + ny * ny;
                if (d > 1.0f) {
                    continue;
                }
                /* 右上方开一个缺口（荷叶特征） */
                if (nx > 0.15f && ny < -0.15f * nx && ny > -0.85f * nx) {
                    continue;
                }
                uint16_t c = (d > 0.80f) ? c_dark : c_mid;
                if (d < 0.30f) {
                    c = c_lit;
                } else if ((ts_hash2(cx + xx, cy + yy) & 31u) == 0u) {
                    c = c_lit;
                }
                ts_put_px(cx + xx, cy + yy, c);
            }
        }
        ts_add_rect(cx - rx - 3, cy - ry - 3, 2 * rx + 7, 2 * ry + 7);
    }
}

static void chinese_draw_plants(int b256)
{
    draw_bamboo(b256);
    draw_lotus(b256);
}

static float chinese_bubble_floor(float x)
{
    return 292.0f + (float)((int)x & 7) * 0.5f;
}

static const fish_spec_t k_chinese_fish[] = {
    /* 红白锦鲤：白底红斑 */
    {54, 22, 19.0f, 0xFFFF, 0xF7BE, 0xFB8E, 0xF9E2, FISH_SHAPE_KOI, FISH_PAT_KOHACU, 0.0f, 0.0f},
    /* 丹顶：白底头顶一点红 */
    {48, 19, 21.0f, 0xFFFF, 0xF7BE, 0xFB8E, 0xF800, FISH_SHAPE_KOI, FISH_PAT_TANCHO, 0.0f, 0.0f},
    /* 黄金：金身 */
    {52, 20, 18.0f, 0xFDE7, 0xFFE0, 0xFD40, 0xFFFF, FISH_SHAPE_KOI, FISH_PAT_GOLD, 0.0f, 0.0f},
    /* 墨鲤：墨身白斑 */
    {50, 19, 22.0f, 0x2146, 0x8410, 0x39E7, 0xEF7D, FISH_SHAPE_KOI, FISH_PAT_INK, 0.0f, 0.0f},
};

/* 鱼巡游水域：底图下半的池面（上为远山雾气，两侧为桥/山石，底为荷叶） */
static const float k_chinese_zone[] = {
    140, 212, 222, 212, 244, 228, 252, 246, 248, 266, 236, 288,
    214, 300, 150, 300, 118, 290, 102, 270, 94, 250, 108, 232, 124, 220,
};

/* M3.10 前景遮挡：池岸两侧芦苇（墨绿细长叶，近景视差 + 柔边），与水墨底图相融 */
static void chinese_reed(float bx, float by, float h, float bend, float w0, float w1, float wave, float ph,
                         uint16_t col, int a0, int a1)
{
    ts_fg_ribbon(bx, by, bx + bend * 0.6f, by - h * 0.55f, bx + bend, by - h, w0, w1, col, a0, a1,
                 wave, 1.1f, ph, 0.0f, 0);
}

static void chinese_draw_fg(int b256)
{
    int dk = 86 + (b256 * 14) / 256;
    uint16_t d0 = ts_dim565(ts_rgb565i(30, 50, 42), b256);
    uint16_t l0 = ts_dim565(ts_rgb565i(86, 110, 88), b256);
    int a_hi = 190 * dk / 100, a_lo = 140 * dk / 100;
    int b_hi = 160 * dk / 100, b_lo = 118 * dk / 100;
    /* 左下池岸芦苇 3 长 + 2 短 */
    chinese_reed(54.0f, 344.0f, 106.0f, 10.0f, 4.2f, 1.3f, 4.5f, 0.2f, d0, a_hi, a_lo);
    chinese_reed(62.0f, 344.0f, 138.0f, -6.0f, 4.8f, 1.3f, 4.5f, 1.5f, d0, a_hi, a_lo);
    chinese_reed(80.0f, 344.0f, 122.0f, -10.0f, 4.4f, 1.3f, 4.5f, 3.6f, d0, a_hi, a_lo);
    chinese_reed(70.0f, 342.0f, 116.0f, -9.0f, 3.0f, 1.0f, 4.0f, 2.1f, l0, b_hi, b_lo);
    chinese_reed(86.0f, 342.0f, 102.0f, -6.0f, 3.0f, 1.0f, 4.0f, 4.0f, l0, b_hi, b_lo);
    /* 右下池岸一小丛（向池心倾斜） */
    int c_hi = 184 * dk / 100, c_lo = 136 * dk / 100;
    int e_hi = 156 * dk / 100, e_lo = 112 * dk / 100;
    chinese_reed(242.0f, 356.0f, 112.0f, -10.0f, 4.0f, 1.3f, 4.2f, 0.5f, d0, c_hi, c_lo);
    chinese_reed(250.0f, 356.0f, 136.0f, -14.0f, 4.4f, 1.3f, 4.2f, 1.9f, d0, c_hi, c_lo);
    chinese_reed(256.0f, 356.0f, 108.0f, -10.0f, 2.8f, 1.0f, 3.8f, 2.5f, l0, e_hi, e_lo);
    chinese_reed(264.0f, 356.0f, 84.0f, -6.0f, 2.8f, 1.0f, 3.8f, 3.7f, l0, e_hi, e_lo);
}

const theme_desc_t k_theme_chinese = {
    .id = "chinese",
    .name = "中式",
    .bg_asset = "zh_bg",
    .build_bg = chinese_build_bg,
    .init = chinese_init,
    .draw_plants = chinese_draw_plants,
    .bubble_floor = chinese_bubble_floor,
    .fish = k_chinese_fish,
    .n_fish = (int)(sizeof(k_chinese_fish) / sizeof(k_chinese_fish[0])),
    .n_bubbles = 6,
    .n_plants = N_BAMBOO + N_LOTUS,
    /* 水池多边形铺满整个池面，鱼群均匀分布 + 互相让位，不再挤在池心 */
    .fish_xmin = 90.0f,
    .fish_xmax = 254.0f,
    .fish_ymin = 210.0f,
    .fish_ymax = 302.0f,
    .fish_zone = k_chinese_zone,
    .fish_zone_n = (int)(sizeof(k_chinese_zone) / sizeof(k_chinese_zone[0]) / 2),
    /* 立体感：淡墨水雾（远鱼融入雾里）、轻舷窗、水面少量光斑；水墨画不烘焙光柱 */
    .fog = TS_RGB(168, 178, 170),
    .glass = 32,
    .caustic = 20,
    .rays = 0,
    .draw_fg = chinese_draw_fg,
    .ripple = 0,
};
