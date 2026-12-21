#include <math.h>

#include "esp_log.h"
#include "tank_scene_internal.h"
#include "tank_theme.h"

/* 北冰洋主题（theme 4）：素材底图 ar_bg（冰架 + 冰柱 + 雪白石床 + 冷光）
 * 动态：冰藻 3 缕、气泡 6；鱼群 5 种 10 条 + 水母 2 只：
 *   北极鳕×2（中上层褐身斑点）、毛鳞鱼×4（上层亮银群游小鱼）、
 *   北极红点鲑×2（中下层深橄榄背 + 橙红点/鳍）、圆鳍鱼×1（贴底蓝灰圆身）、
 *   格陵兰鲽×1（贴底炭灰扁平身）；夜晚极光冷绿柔光 */

static const char *TAG = "theme_arctic";

#define N_ALGAE 3
#define ARCTIC_FLOOR 320.0f

typedef struct {
    float bx, by, h, amp, phase;
} algae_t;

static algae_t s_alg[N_ALGAE];
static bool s_warned;

static void arctic_init(void)
{
    static const float bx[N_ALGAE] = {150.0f, 174.0f, 198.0f};
    static const float hh[N_ALGAE] = {30.0f, 38.0f, 26.0f};
    for (int i = 0; i < N_ALGAE; i++) {
        algae_t *a = &s_alg[i];
        a->bx = bx[i] + (ts_frand() - 0.5f) * 6.0f;
        a->by = 324.0f + (float)(i & 1) * 3.0f;
        a->h = hh[i] + ts_frand() * 6.0f;
        a->amp = 4.0f + ts_frand() * 3.0f;
        a->phase = ts_frand() * 2.0f * TS_PI;
    }
}

static void draw_algae(int b256)
{
    uint16_t c_dark = ts_dim565(ts_rgb565i(26, 84, 96), b256);
    uint16_t c_mid = ts_dim565(ts_rgb565i(58, 132, 134), b256);
    uint16_t c_lit = ts_dim565(ts_rgb565i(132, 190, 180), b256);
    for (int k = 0; k < N_ALGAE; k++) {
        const algae_t *a = &s_alg[k];
        int base_y = (int)a->by;
        int n = (int)a->h;
        int minx = 9999, maxx = -9999;
        for (int i = 0; i <= n; i++) {
            float f = (float)i / (float)n;
            float bend = a->amp * f * f;
            int px = (int)lroundf(a->bx + ts_wsinf(ts_t * 0.95f + a->phase + f * 1.6f) * bend);
            int py = base_y - i;
            if (px < minx) {
                minx = px;
            }
            if (px > maxx) {
                maxx = px;
            }
            uint16_t c = (f < 0.30f) ? c_dark : ((f < 0.75f) ? c_mid : c_lit);
            ts_put_px(px, py, c);
            if (f < 0.80f) {
                ts_put_px(px + 1, py, (f < 0.30f) ? c_dark : c_mid);
            }
            if (f < 0.5f) {
                ts_put_px(px - 1, py, c_dark);
            }
        }
        ts_add_rect(minx - 3, base_y - n - 3, maxx - minx + 8, n + 8);
    }
}

static float arctic_bubble_floor(float x)
{
    return ARCTIC_FLOOR + (float)((int)x & 3) * 0.8f;
}

static const fish_spec_t k_arctic_fish[] = {
    /* 北极鳕 2 条：褐黄背 + 深色斑点 + 奶白侧线；中上层 */
    {48, 17, 24.0f, TS_RGB(148, 136, 110), TS_RGB(234, 228, 210), TS_RGB(120, 110, 88), TS_RGB(86, 76, 56),
     FISH_SHAPE_SLIM, FISH_PAT_SPECKLE, 0.10f, 0.75f},
    {40, 15, 26.0f, TS_RGB(154, 142, 116), TS_RGB(236, 230, 214), TS_RGB(126, 116, 94), TS_RGB(92, 82, 62),
     FISH_SHAPE_SLIM, FISH_PAT_SPECKLE, 0.20f, 0.80f},
    /* 毛鳞鱼群 4 条：蓝绿背 + 亮银侧带，上层快游小鱼（同花纹自动成一群） */
    {24, 9, 42.0f, TS_RGB(96, 140, 170), TS_RGB(240, 247, 250), TS_RGB(186, 214, 228), TS_RGB(232, 244, 250),
     FISH_SHAPE_SLIM, FISH_PAT_CAPELIN, 0.05f, 0.58f},
    {22, 9, 44.0f, TS_RGB(104, 148, 178), TS_RGB(244, 248, 250), TS_RGB(190, 216, 230), TS_RGB(238, 248, 252),
     FISH_SHAPE_SLIM, FISH_PAT_CAPELIN, 0.05f, 0.58f},
    {23, 9, 40.0f, TS_RGB(90, 134, 164), TS_RGB(236, 244, 248), TS_RGB(180, 210, 226), TS_RGB(226, 240, 248),
     FISH_SHAPE_SLIM, FISH_PAT_CAPELIN, 0.05f, 0.58f},
    {21, 8, 45.0f, TS_RGB(110, 152, 180), TS_RGB(246, 250, 252), TS_RGB(192, 218, 232), TS_RGB(240, 250, 252),
     FISH_SHAPE_SLIM, FISH_PAT_CAPELIN, 0.05f, 0.58f},
    /* 北极红点鲑 2 条：深橄榄背 + 稀疏橙红点 + 橙红鳍/淡桃腹；中下层 */
    {44, 17, 32.0f, TS_RGB(58, 88, 84), TS_RGB(250, 204, 172), TS_RGB(240, 118, 56), TS_RGB(250, 112, 48),
     FISH_SHAPE_SLIM, FISH_PAT_CHAR, 0.25f, 0.88f},
    {38, 15, 34.0f, TS_RGB(52, 82, 80), TS_RGB(248, 196, 158), TS_RGB(238, 110, 50), TS_RGB(248, 96, 40),
     FISH_SHAPE_SLIM, FISH_PAT_CHAR, 0.25f, 0.88f},
    /* 圆鳍鱼 1 条：蓝灰圆胖身 + 深色云斑 + 浅腹；贴底慢游 */
    {36, 26, 15.0f, TS_RGB(88, 118, 150), TS_RGB(204, 222, 236), TS_RGB(132, 158, 184), TS_RGB(48, 64, 92),
     FISH_SHAPE_OVAL, FISH_PAT_LUMP, 0.66f, 0.98f},
    /* 格陵兰鲽 1 条：炭灰扁平身 + 浅灰云斑 + 深色鳍；贴底滑行 */
    {46, 18, 13.0f, TS_RGB(92, 86, 82), TS_RGB(198, 200, 202), TS_RGB(72, 70, 72), TS_RGB(150, 148, 142),
     FISH_SHAPE_OVAL, FISH_PAT_FLAT, 0.74f, 1.0f},
    /* 水母 2 只：半透明冷白伞盖 + 淡粉边；中层漂游 */
    {26, 38, 13.0f, TS_RGB(200, 238, 250), TS_RGB(246, 200, 232), TS_RGB(186, 222, 244), 0xFFFF,
     FISH_SHAPE_JELLY, FISH_PAT_JELLY, 0.30f, 0.85f},
    {22, 32, 11.0f, TS_RGB(206, 240, 250), TS_RGB(242, 206, 232), TS_RGB(190, 224, 244), 0xFFFF,
     FISH_SHAPE_JELLY, FISH_PAT_JELLY, 0.30f, 0.85f},
};

/* 鱼巡游水域：冰架下方到雪石床之间的整片开阔水体（两侧留出冰墙） */
static const float k_arctic_zone[] = {
    118, 96, 242, 96, 268, 118, 288, 150, 298, 190, 294, 230,
    280, 262, 258, 282, 225, 290, 135, 290, 102, 282, 80, 262,
    66, 230, 62, 190, 74, 150, 96, 118,
};

static void arctic_build_bg(int lvl)
{
    if (!ts_bg_load_asset("ar_bg", lvl)) {
        if (!s_warned) {
            s_warned = true;
            ESP_LOGW(TAG, "asset 'ar_bg' unavailable, using plain ice-water fallback");
        }
        int b256 = ts_lvl_to_b256(lvl);
        for (int y = 0; y < TS_H; y++) {
            float t = (float)y / (float)(TS_H - 1);
            uint16_t c = ts_dim565(ts_rgb565i((int)(150 - 120 * t), (int)(205 - 140 * t), (int)(230 - 110 * t)), b256);
            for (int x = 0; x < TS_W; x++) {
                ts_bg[(size_t)y * TS_W + x] = c;
            }
        }
        return;
    }
    /* 夜晚极光：冷绿柔光在水层上部 */
    int b256 = ts_lvl_to_b256(lvl);
    if (b256 < 195) {
        float k = (float)(195 - b256) / 105.0f;
        if (k > 1.0f) {
            k = 1.0f;
        }
        ts_bg_add_glow(180, 74, 130, k * 0.85f, 1.0f, 8.0f, 5.0f);
        ts_bg_add_glow(120, 56, 80, k * 0.60f, 1.0f, 6.0f, 4.0f);
    }
}

/* M3.10 前景遮挡：左下/右下半透明磨砂冰棱（受光面冰蓝白、背光面深蓝） */
static void arctic_draw_fg(int b256)
{
    int dk = 84 + (b256 * 16) / 256;
    uint16_t lit = ts_dim565(ts_rgb565i(188, 226, 246), b256);
    uint16_t dark = ts_dim565(ts_rgb565i(18, 56, 92), b256);
    ts_fg_shard(96.0f, 348.0f, 124.0f, 246.0f, 13.0f, lit, dark, 150 * dk / 100, 0.92f);
    ts_fg_shard(76.0f, 338.0f, 60.0f, 270.0f, 9.0f, lit, dark, 128 * dk / 100, 0.90f);
    ts_fg_shard(294.0f, 330.0f, 276.0f, 272.0f, 8.0f, lit, dark, 118 * dk / 100, 0.88f);
}

const theme_desc_t k_theme_arctic = {
    .id = "arctic",
    .name = "北冰洋",
    .bg_asset = "ar_bg",
    .build_bg = arctic_build_bg,
    .init = arctic_init,
    .draw_plants = draw_algae,
    .bubble_floor = arctic_bubble_floor,
    .fish = k_arctic_fish,
    .n_fish = (int)(sizeof(k_arctic_fish) / sizeof(k_arctic_fish[0])),
    .n_bubbles = 6,
    .n_plants = N_ALGAE,
    /* 水域多边形：中央到两侧冰墙之间的整片水体，避开上部冰架与底部雪石 */
    .fish_xmin = 62.0f,
    .fish_xmax = 298.0f,
    .fish_ymin = 96.0f,
    .fish_ymax = 290.0f,
    .fish_zone = k_arctic_zone,
    .fish_zone_n = (int)(sizeof(k_arctic_zone) / sizeof(k_arctic_zone[0]) / 2),
    /* 立体感：冰冷蓝雾、强舷窗暗角、中等焦散与顶光光柱 */
    .fog = TS_RGB(112, 170, 208),
    .glass = 85,
    .caustic = 46,
    .rays = 50,
    .draw_fg = arctic_draw_fg,
    .ripple = 0,
};
