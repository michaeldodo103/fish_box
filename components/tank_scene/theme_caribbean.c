#include <math.h>

#include "esp_log.h"
#include "tank_scene_internal.h"
#include "tank_theme.h"

/* 加勒比主题（theme 2）：素材底图 cb_bg（白沙滩 + 珊瑚礁 + 绿松石海水）
 * 动态：宽叶海草 3 簇、气泡 10、小丑鱼 / 蓝吊 / 黄尾笛鲷 各 2 条；夜晚月光蓝冷光 */

static const char *TAG = "theme_caribbean";

#define N_CLUMPS 3
#define BLADES_PER_CLUMP 4
#define CARIB_FLOOR 298.0f

typedef struct {
    float bx, by, h, amp, phase;
} clump_t;

static clump_t s_clump[N_CLUMPS];

static void caribbean_init(void)
{
    static const float bx[N_CLUMPS] = {128.0f, 180.0f, 226.0f};
    static const float by[N_CLUMPS] = {296.0f, 304.0f, 298.0f};
    static const float hh[N_CLUMPS] = {50.0f, 64.0f, 44.0f};
    for (int i = 0; i < N_CLUMPS; i++) {
        clump_t *c = &s_clump[i];
        c->bx = bx[i] + (ts_frand() - 0.5f) * 8.0f;
        c->by = by[i];
        c->h = hh[i] + ts_frand() * 8.0f;
        c->amp = 7.0f + ts_frand() * 4.0f;
        c->phase = ts_frand() * 2.0f * TS_PI;
    }
}

static void draw_seagrass(int b256)
{
    uint16_t c_dark = ts_dim565(ts_rgb565i(18, 92, 62), b256);
    uint16_t c_mid = ts_dim565(ts_rgb565i(42, 138, 86), b256);
    uint16_t c_lit = ts_dim565(ts_rgb565i(112, 178, 110), b256);

    for (int c = 0; c < N_CLUMPS; c++) {
        const clump_t *cl = &s_clump[c];
        int base_y = (int)cl->by;
        int minx = 9999, maxx = -9999;
        for (int b = 0; b < BLADES_PER_CLUMP; b++) {
            float hsh = 0.52f + 0.16f * (float)b;
            int len = (int)(cl->h * hsh);
            float xoff = ((float)b - 1.5f) * 3.4f;
            float ph = cl->phase + (float)b * 0.9f;
            for (int i = 0; i <= len; i++) {
                float f = (float)i / (float)len;
                float tilt = 1.0f + 0.16f * (float)(b - 1);
                float bend = cl->amp * (0.45f + 0.55f * f * f) * tilt;
                int px = (int)lroundf(cl->bx + xoff + ts_wsinf(ts_t * 1.1f + ph + f * 1.8f) * bend);
                int py = base_y - i;
                if (px < minx) {
                    minx = px;
                }
                if (px > maxx) {
                    maxx = px;
                }
                uint16_t col = (f < 0.28f) ? c_dark : ((f < 0.76f) ? c_mid : c_lit);
                ts_put_px(px, py, col);
                ts_put_px(px + 1, py, (f < 0.76f) ? c_mid : c_lit);
                if (f < 0.70f) {
                    ts_put_px(px - 1, py, c_dark);
                }
            }
        }
        ts_add_rect(minx - 4, base_y - (int)cl->h - 4, maxx - minx + 10, (int)cl->h + 10);
    }
}

static float caribbean_bubble_floor(float x)
{
    return CARIB_FLOOR + (float)((int)x & 3) * 0.8f;
}

static const fish_spec_t k_caribbean_fish[] = {
    /* 小丑鱼 ×2：橙底白环带黑边；贴珊瑚下层 */
    {32, 18, 36.0f, TS_RGB(255, 122, 16), TS_RGB(255, 170, 70), TS_RGB(255, 150, 40), 0xFFFF,
     FISH_SHAPE_OVAL, FISH_PAT_CLOWN, 0.50f, 0.95f},
    {30, 17, 34.0f, TS_RGB(255, 122, 16), TS_RGB(255, 170, 70), TS_RGB(255, 150, 40), 0xFFFF,
     FISH_SHAPE_OVAL, FISH_PAT_CLOWN, 0.50f, 0.95f},
    /* 蓝吊 ×2：宝蓝身 + 深色斑块 + 黄尾；中层 */
    {38, 20, 34.0f, TS_RGB(20, 92, 220), TS_RGB(90, 160, 245), TS_RGB(255, 220, 50), TS_RGB(10, 20, 60),
     FISH_SHAPE_OVAL, FISH_PAT_BLUETANG, 0.18f, 0.72f},
    {35, 19, 36.0f, TS_RGB(20, 92, 220), TS_RGB(90, 160, 245), TS_RGB(255, 220, 50), TS_RGB(10, 20, 60),
     FISH_SHAPE_OVAL, FISH_PAT_BLUETANG, 0.18f, 0.72f},
    /* 黄尾笛鲷 ×2：银身 + 黄侧线 + 黄尾；中上层 */
    {40, 17, 42.0f, TS_RGB(205, 215, 225), TS_RGB(245, 248, 250), TS_RGB(255, 215, 60), TS_RGB(255, 205, 50),
     FISH_SHAPE_OVAL, FISH_PAT_SNAPPER, 0.08f, 0.60f},
    {37, 16, 44.0f, TS_RGB(205, 215, 225), TS_RGB(245, 248, 250), TS_RGB(255, 215, 60), TS_RGB(255, 205, 50),
     FISH_SHAPE_OVAL, FISH_PAT_SNAPPER, 0.08f, 0.60f},
    /* 狮子鱼：奶白底 + 锈红/暗红竖带，慢游于珊瑚上方 */
    {38, 26, 18.0f, TS_RGB(246, 224, 206), TS_RGB(252, 242, 232), TS_RGB(214, 88, 60), TS_RGB(140, 48, 38),
     FISH_SHAPE_OVAL, FISH_PAT_LION, 0.42f, 0.95f},
    /* 梭鱼：青灰背 + 银侧 + 暗色横带，细长快游于上层 */
    {54, 14, 30.0f, TS_RGB(86, 112, 134), TS_RGB(238, 244, 248), TS_RGB(98, 118, 132), TS_RGB(214, 226, 234),
     FISH_SHAPE_SLIM, FISH_PAT_BARRACUDA, 0.02f, 0.52f},
};

/* 鱼巡游水域：上部开阔水面全宽，向下在两片珊瑚礁之间收窄到沙床前 */
static const float k_caribbean_zone[] = {
    58, 58, 302, 58, 322, 92, 306, 126, 288, 152, 276, 186, 264, 218,
    250, 246, 230, 266, 208, 280, 180, 285, 152, 280, 136, 262,
    132, 238, 120, 210, 108, 178, 96, 150, 80, 120, 62, 90,
};

static bool s_warned;

static void caribbean_build_bg(int lvl)
{
    if (!ts_bg_load_asset("cb_bg", lvl)) {
        if (!s_warned) {
            s_warned = true;
            ESP_LOGW(TAG, "asset 'cb_bg' unavailable, using plain water fallback");
        }
        int b256 = ts_lvl_to_b256(lvl);
        for (int y = 0; y < TS_H; y++) {
            float t = (float)y / (float)(TS_H - 1);
            uint16_t c = ts_dim565(ts_rgb565i((int)(40 + 70 * t), (int)(170 - 70 * t), (int)(200 - 40 * t)), b256);
            for (int x = 0; x < TS_W; x++) {
                ts_bg[(size_t)y * TS_W + x] = c;
            }
        }
        return;
    }
    /* 夜晚月光蓝：冷色柔光自水面落下 */
    int b256 = ts_lvl_to_b256(lvl);
    if (b256 < 195) {
        float k = (float)(195 - b256) / 105.0f;
        if (k > 1.0f) {
            k = 1.0f;
        }
        ts_bg_add_glow(180, 38, 150, k * 0.9f, 1.5f, 4.0f, 9.0f);
    }
}

const theme_desc_t k_theme_caribbean = {
    .id = "caribbean",
    .name = "加勒比",
    .bg_asset = "cb_bg",
    .build_bg = caribbean_build_bg,
    .init = caribbean_init,
    .draw_plants = draw_seagrass,
    .bubble_floor = caribbean_bubble_floor,
    .fish = k_caribbean_fish,
    .n_fish = (int)(sizeof(k_caribbean_fish) / sizeof(k_caribbean_fish[0])),
    .n_bubbles = 10,
    .n_plants = N_CLUMPS,
    /* 水域多边形：避开两侧珊瑚与底部沙床 */
    .fish_xmin = 56.0f,
    .fish_xmax = 324.0f,
    .fish_ymin = 58.0f,
    .fish_ymax = 286.0f,
    .fish_zone = k_caribbean_zone,
    .fish_zone_n = (int)(sizeof(k_caribbean_zone) / sizeof(k_caribbean_zone[0]) / 2),
    /* 立体感：湛蓝海水雾、强舷窗暗角与焦散、顶光光柱 */
    .fog = TS_RGB(32, 126, 186),
    .glass = 85,
    .caustic = 80,
    .rays = 55,
};
