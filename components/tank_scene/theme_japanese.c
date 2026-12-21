#include <math.h>

#include "esp_log.h"
#include "tank_scene_internal.h"
#include "tank_theme.h"

/* 日式主题（theme 3）：素材底图 jp_bg（枯山水石组 + 石灯笼 + 樱枝 + 苔地）
 * 动态：左侧竹 2 根、飘落樱花瓣 12 片、气泡 4；鱼只放进左下角庭院水池：
 * 红白/黄金锦鲤 2 条 + 青鳉 4 条（群游）；上方空白庭园留白，夜晚石灯笼暖光 */

static const char *TAG = "theme_japanese";

#define N_BAMBOO 2
#define N_PETALS 12
#define JP_LANTERN_X 314
#define JP_LANTERN_Y 207
#define JP_BAMBOO_BASE_Y 326

typedef struct {
    float bx, h, amp, phase;
} bamboo_t;

typedef struct {
    float x0, y0, vy, vx, phase, sway;
} petal_t;

static bamboo_t s_bam[N_BAMBOO];
static petal_t s_pet[N_PETALS];
static bool s_warned;

static void japanese_init(void)
{
    for (int i = 0; i < N_BAMBOO; i++) {
        bamboo_t *b = &s_bam[i];
        b->bx = (i == 0) ? 38.0f : 56.0f;
        b->h = (i == 0) ? 84.0f + ts_frand() * 10.0f : 68.0f + ts_frand() * 8.0f;
        b->amp = 4.0f + ts_frand() * 2.5f;
        b->phase = ts_frand() * 2.0f * TS_PI;
    }
    for (int i = 0; i < N_PETALS; i++) {
        petal_t *p = &s_pet[i];
        p->x0 = 112.0f + ts_frand() * 236.0f;
        p->y0 = ts_frand() * 280.0f;
        p->vy = 14.0f + ts_frand() * 14.0f;
        p->vx = -(2.0f + ts_frand() * 4.0f);
        p->phase = ts_frand() * 2.0f * TS_PI;
        p->sway = 4.0f + ts_frand() * 5.0f;
    }
}

static void draw_bamboo(int b256)
{
    uint16_t c_dark = ts_dim565(ts_rgb565i(34, 58, 40), b256);
    uint16_t c_mid = ts_dim565(ts_rgb565i(62, 98, 58), b256);
    uint16_t c_node = ts_dim565(ts_rgb565i(120, 140, 84), b256);
    uint16_t c_lit = ts_dim565(ts_rgb565i(98, 130, 76), b256);
    uint16_t c_leaf = ts_dim565(ts_rgb565i(52, 90, 52), b256);

    for (int s = 0; s < N_BAMBOO; s++) {
        const bamboo_t *b = &s_bam[s];
        int n = (int)b->h;
        int minx = 9999, maxx = -9999;
        for (int i = 0; i <= n; i++) {
            float f = (float)i / (float)n;
            float bend = b->amp * f * f;
            int px = (int)lroundf(b->bx + ts_wsinf(ts_t * 0.7f + b->phase + f * 1.2f) * bend);
            int py = JP_BAMBOO_BASE_Y - i;
            if (px < minx) {
                minx = px;
            }
            if (px > maxx) {
                maxx = px;
            }
            bool node = (i > 0 && (i % 24) == 0);
            uint16_t c = node ? c_node : c_mid;
            ts_put_px(px - 1, py, c_dark);
            ts_put_px(px, py, c);
            ts_put_px(px + 1, py, c_mid);
            if (node) {
                ts_put_px(px - 2, py, c_node);
                ts_put_px(px + 2, py, c_node);
            }
            if (f > 0.40f && (i % 28) == 10) {
                int side = (((i / 28) + s) & 1) ? 1 : -1;
                for (int k = 1; k <= 6; k++) {
                    int lx = px + side * (1 + k);
                    int ly = py - (k * 2) / 3;
                    ts_put_px(lx, ly, (k < 3) ? c_lit : c_leaf);
                    if (k < 4) {
                        ts_put_px(lx, ly + 1, c_leaf);
                    }
                    if (k < 2) {
                        ts_put_px(lx, ly - 1, c_lit);
                    }
                }
            }
        }
        ts_add_rect(minx - 10, JP_BAMBOO_BASE_Y - n - 14, (maxx - minx) + 22, n + 20);
    }
}

static void draw_petals(int b256)
{
    uint16_t c_pink = ts_dim565(ts_rgb565i(248, 176, 198), b256);
    uint16_t c_light = ts_dim565(ts_rgb565i(255, 226, 236), b256);
    for (int i = 0; i < N_PETALS; i++) {
        const petal_t *p = &s_pet[i];
        float span = 262.0f;
        float tau = fmodf(p->y0 / p->vy + ts_t, span / p->vy);
        float y = 28.0f + p->vy * tau;
        float x = p->x0 + p->vx * tau + ts_wsinf(ts_t * 1.4f + p->phase) * p->sway;
        float dx = x - 180.0f;
        float dy = y - 180.0f;
        if (dx * dx + dy * dy > 172.0f * 172.0f) {
            continue;
        }
        int ix = (int)lroundf(x);
        int iy = (int)lroundf(y);
        ts_put_px(ix, iy, c_light);
        ts_put_px(ix + 1, iy, c_pink);
        ts_put_px(ix + 1, iy + 1, c_pink);
        ts_put_px(ix + 2, iy + 1, c_light);
        ts_add_rect(ix - 1, iy - 1, 5, 4);
    }
}

static void japanese_draw_plants(int b256)
{
    draw_bamboo(b256);
    draw_petals(b256);
}

static float japanese_bubble_floor(float x)
{
    return 296.0f + (float)((int)x & 3);
}

static const fish_spec_t k_japanese_fish[] = {
    /* 红白锦鲤（慢游，池中下层） */
    {38, 16, 16.0f, 0xFFFF, TS_RGB(232, 232, 224), TS_RGB(250, 150, 110), TS_RGB(232, 34, 34),
     FISH_SHAPE_KOI, FISH_PAT_KOHACU, 0.15f, 0.90f},
    /* 黄金锦鲤 */
    {36, 15, 15.0f, TS_RGB(255, 202, 44), TS_RGB(255, 236, 142), TS_RGB(255, 168, 40), 0xFFFF,
     FISH_SHAPE_KOI, FISH_PAT_GOLD, 0.15f, 0.90f},
    /* 青鳉 2 条：青背银腹细长小鱼；近水面群游 */
    {21, 9, 28.0f, TS_RGB(74, 128, 140), TS_RGB(232, 238, 232), TS_RGB(176, 208, 208), TS_RGB(214, 226, 214),
     FISH_SHAPE_SLIM, FISH_PAT_MEDAKA, 0.10f, 0.82f},
    {20, 8, 30.0f, TS_RGB(74, 128, 140), TS_RGB(232, 238, 232), TS_RGB(176, 208, 208), TS_RGB(214, 226, 214),
     FISH_SHAPE_SLIM, FISH_PAT_MEDAKA, 0.10f, 0.82f},
    /* 黄金青鳉 2 条：金橙背 + 浅金侧带 */
    {21, 9, 27.0f, TS_RGB(244, 188, 104), TS_RGB(255, 232, 178), TS_RGB(250, 204, 122), TS_RGB(255, 222, 150),
     FISH_SHAPE_SLIM, FISH_PAT_MEDAKA, 0.10f, 0.82f},
    {19, 8, 32.0f, TS_RGB(246, 194, 110), TS_RGB(255, 234, 184), TS_RGB(250, 206, 126), TS_RGB(255, 224, 154),
     FISH_SHAPE_SLIM, FISH_PAT_MEDAKA, 0.10f, 0.82f},
};

/* 鱼巡游水域：庭院左下角水池（x≈94..200, y≈270..308），其余为枯山水与空白留白 */
static const float k_japanese_zone[] = {
    100, 274, 150, 270, 190, 276, 200, 288, 198, 300,
    188, 308, 150, 309, 112, 307, 98, 298, 94, 286,
};

static void japanese_build_bg(int lvl)
{
    if (!ts_bg_load_asset("jp_bg", lvl)) {
        if (!s_warned) {
            s_warned = true;
            ESP_LOGW(TAG, "asset 'jp_bg' unavailable, using plain garden fallback");
        }
        int b256 = ts_lvl_to_b256(lvl);
        for (int y = 0; y < TS_H; y++) {
            float t = (float)y / (float)(TS_H - 1);
            uint16_t c = ts_dim565(ts_rgb565i((int)(188 - 30 * t), (int)(196 - 22 * t), (int)(170 - 40 * t)), b256);
            for (int x = 0; x < TS_W; x++) {
                ts_bg[(size_t)y * TS_W + x] = c;
            }
        }
        return;
    }
    /* 夜晚石灯笼暖光（含地面淡反光） */
    int b256 = ts_lvl_to_b256(lvl);
    if (b256 < 200) {
        float k = (float)(200 - b256) / 100.0f;
        if (k > 1.0f) {
            k = 1.0f;
        }
        ts_bg_add_glow(JP_LANTERN_X, JP_LANTERN_Y, 32, k * 0.95f, 15.0f, 10.0f, 2.5f);
        ts_bg_add_glow(JP_LANTERN_X, JP_LANTERN_Y + 44, 18, k * 0.6f, 9.0f, 6.0f, 1.5f);
    }
}

/* M3.10 前景遮挡：池畔右侧细草 + 左上垂枝带叶（近景视差 + 柔边），色调贴合枯山水 */
static void japanese_reed(float bx, float by, float h, float bend, float w0, float w1, float wave, float ph,
                          uint16_t col, int a0, int a1)
{
    ts_fg_ribbon(bx, by, bx + bend * 0.6f, by - h * 0.55f, bx + bend, by - h, w0, w1, col, a0, a1,
                 wave, 1.1f, ph, 0.0f, 0);
}

static void japanese_draw_fg(int b256)
{
    int dk = 86 + (b256 * 14) / 256;
    uint16_t d0 = ts_dim565(ts_rgb565i(44, 62, 46), b256);
    uint16_t l0 = ts_dim565(ts_rgb565i(98, 120, 90), b256);
    /* 池畔右侧细草（根在屏下缘外，底端不可见） */
    japanese_reed(196.0f, 368.0f, 108.0f, -8.0f, 3.4f, 1.1f, 3.2f, 0.4f, d0, 178 * dk / 100, 128 * dk / 100);
    japanese_reed(205.0f, 368.0f, 92.0f, 7.0f, 3.0f, 1.1f, 3.2f, 1.6f, d0, 178 * dk / 100, 128 * dk / 100);
    japanese_reed(214.0f, 368.0f, 116.0f, -6.0f, 3.6f, 1.1f, 3.2f, 2.8f, d0, 178 * dk / 100, 128 * dk / 100);
    japanese_reed(202.0f, 368.0f, 102.0f, -6.0f, 2.4f, 0.9f, 3.0f, 0.8f, l0, 146 * dk / 100, 104 * dk / 100);
    japanese_reed(219.0f, 368.0f, 100.0f, -5.0f, 2.4f, 0.9f, 3.0f, 3.4f, l0, 146 * dk / 100, 104 * dk / 100);
    /* 左上垂枝带叶 */
    float sway = 2.2f * ts_wsinf(0.55f * ts_t + 0.4f);
    float x0 = 42.0f, y0 = 50.0f, x1 = 66.0f + sway, y1 = 92.0f, x2 = 58.0f + sway * 1.7f, y2 = 150.0f;
    uint16_t br = ts_dim565(ts_rgb565i(54, 62, 48), b256);
    uint16_t lf = ts_dim565(ts_rgb565i(66, 86, 58), b256);
    ts_fg_ribbon(x0, y0, x1, y1, x2, y2, 3.8f, 1.1f, br, 182 * dk / 100, 132 * dk / 100, 0.0f, 1.1f, 0.0f, 0.0f, 0);
    for (int i = 0; i < 8; i++) {
        float u = 0.20f + 0.105f * (float)i;
        float v = 1.0f - u;
        float lx = v * v * x0 + 2.0f * v * u * x1 + u * u * x2;
        float ly = v * v * y0 + 2.0f * v * u * y1 + u * u * y2;
        float side = (i & 1) ? -1.0f : 1.0f;
        ts_fg_blob(lx + side * 6.5f, ly + 2.0f, 6.8f, 2.5f, side * 0.5f + 0.15f, lf, 150 * dk / 100);
    }
}

const theme_desc_t k_theme_japanese = {
    .id = "japanese",
    .name = "日式",
    .bg_asset = "jp_bg",
    .build_bg = japanese_build_bg,
    .init = japanese_init,
    .draw_plants = japanese_draw_plants,
    .bubble_floor = japanese_bubble_floor,
    .fish = k_japanese_fish,
    .n_fish = (int)(sizeof(k_japanese_fish) / sizeof(k_japanese_fish[0])),
    .n_bubbles = 4,
    .n_plants = N_BAMBOO + N_PETALS,
    /* 鱼只进左下角水池，不再漂在画面中央的留白上 */
    .fish_xmin = 90.0f,
    .fish_xmax = 205.0f,
    .fish_ymin = 268.0f,
    .fish_ymax = 312.0f,
    .fish_zone = k_japanese_zone,
    .fish_zone_n = (int)(sizeof(k_japanese_zone) / sizeof(k_japanese_zone[0]) / 2),
    /* 立体感：庭园淡雾、轻舷窗、池面微光斑；不烘焙光柱 */
    .fog = TS_RGB(182, 186, 170),
    .glass = 30,
    .caustic = 22,
    .rays = 0,
    .draw_fg = japanese_draw_fg,
    .ripple = 0,
};
