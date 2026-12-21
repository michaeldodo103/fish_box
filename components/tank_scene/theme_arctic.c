#include <math.h>

#include "esp_log.h"
#include "tank_scene_internal.h"
#include "tank_theme.h"

/* 北冰洋主题（theme 4）：素材底图 ar_bg（冰架 + 冰柱 + 雪白石床 + 冷光）
 * 动态：冰藻 3 缕、气泡 6、鳕鱼 2 条 + 北极红点鲑 2 条 + 水母 2 只；夜晚极光冷绿柔光 */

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
    /* 鳕鱼 2 条：褐身斑点 + 浅侧线 */
    {46, 16, 22.0f, TS_RGB(118, 108, 80), TS_RGB(226, 220, 196), TS_RGB(106, 98, 74), TS_RGB(64, 58, 44),
     FISH_SHAPE_SLIM, FISH_PAT_SPECKLE},
    {42, 15, 24.0f, TS_RGB(126, 114, 84), TS_RGB(230, 224, 200), TS_RGB(112, 102, 76), TS_RGB(70, 62, 46),
     FISH_SHAPE_SLIM, FISH_PAT_SPECKLE},
    /* 北极红点鲑 2 条：橄榄背红点 + 橙红鳍 */
    {40, 15, 30.0f, TS_RGB(84, 104, 94), TS_RGB(244, 206, 182), TS_RGB(232, 112, 62), TS_RGB(236, 92, 52),
     FISH_SHAPE_SLIM, FISH_PAT_CHAR},
    {38, 14, 32.0f, TS_RGB(90, 110, 98), TS_RGB(246, 212, 190), TS_RGB(232, 112, 62), TS_RGB(236, 92, 52),
     FISH_SHAPE_SLIM, FISH_PAT_CHAR},
    /* 水母 2 只：半透明冷白伞盖 + 淡粉边 */
    {26, 38, 13.0f, TS_RGB(200, 238, 250), TS_RGB(246, 200, 232), TS_RGB(186, 222, 244), 0xFFFF,
     FISH_SHAPE_JELLY, FISH_PAT_JELLY},
    {22, 32, 11.0f, TS_RGB(206, 240, 250), TS_RGB(242, 206, 232), TS_RGB(190, 224, 244), 0xFFFF,
     FISH_SHAPE_JELLY, FISH_PAT_JELLY},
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
    /* 中央水体，避开上部冰架、两侧冰墙与底部雪石 */
    .fish_xmin = 104.0f,
    .fish_xmax = 236.0f,
    .fish_ymin = 112.0f,
    .fish_ymax = 266.0f,
};
