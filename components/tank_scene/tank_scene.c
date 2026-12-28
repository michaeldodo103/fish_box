#include "tank_scene.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "bsp_lcd.h"
#include "clock_face.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fish.h"
#include "hud_font.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "tank_assets.h"
#include "tank_render.h"
#include "tank_scene_internal.h"
#include "tank_theme.h"

static const char *TAG = "tank_scene";

#define MAX_RECTS 128
#define MAX_FOOD  12
#define DEFAULT_ROTATE_SEC 600.0f
#define DEFAULT_TOD       0.42f
#define DEFAULT_DAY_SEC   600.0f
#define FOOD_LIFE_SEC     30.0f /* 未被吃掉的食物约 30 s 后消失 */
#define SCARE_SEC         2.4f
#define CFG_NS            "fishbox"

/* ---------- 引擎共享状态（内部头文件导出给主题/鱼形文件） ---------- */
uint16_t *ts_fb; /* = tr_framebuffer() */
uint16_t *ts_bg; /* 静态层：当前主题背景（PSRAM，360x360 RGB565） */
float ts_t;      /* 模拟时间（秒） */
uint32_t ts_rng = 0x9E3779B9u;
float ts_fish_xmin = 46.0f, ts_fish_xmax = 314.0f, ts_fish_ymin = 44.0f, ts_fish_ymax = 268.0f;
fish_t *ts_roster;
int ts_roster_n;
/* M3.9 立体感：虚拟相机漂移（全场景视差）与当前主题雾色 */
float ts_cam_x, ts_cam_y;
uint16_t ts_fog = 0x7CE0;

/* 当前主题的鱼水域多边形（apply_theme 时从 theme_desc 绑定） */
static const float *s_zone;
static int s_zone_n;

typedef struct {
    int16_t x, y, w, h;
} rect_t;

static bool s_ready;

static float s_tod = 0.42f; /* 0=午夜 0.5=正午 */
static float s_day_sec = 600.0f;
static int s_blevel = -1;   /* 当前亮度档，-1 表示需重建静态层 */
static bool s_full = true;  /* 下一帧全屏重建 + 全推 */
static bool s_overflow;     /* 本帧动态矩形溢出 → 下帧全重建 */

static rect_t s_cur[MAX_RECTS];
static rect_t s_prev[MAX_RECTS];
static int s_ncur, s_nprev;

static uint32_t s_frames;
static int64_t s_fps_t0;
static float s_fps;
static float s_step_ms; /* ts_step 平均耗时（ms，EMA） */

/* 分阶段耗时（按 1 秒统计窗口平均，ms/帧） */
#define PH_RESTORE 0
#define PH_WEEDS   1
#define PH_BUBBLES 2
#define PH_FISH    3
#define PH_BG      4
#define PH_RIPPLE  5
#define PH_FG      6
#define PH_N       7
static int64_t s_acc_t[PH_N];
static float s_phase_ms[PH_N];
static int s_bg_builds;

/* ---------- 主题/轮换 ---------- */
static const theme_desc_t *const k_themes[] = {
    &k_theme_tropical, &k_theme_chinese, &k_theme_caribbean, &k_theme_japanese, &k_theme_arctic};
#define N_THEMES ((int)(sizeof(k_themes) / sizeof(k_themes[0])))

static const theme_desc_t *s_theme;
static int s_theme_idx;
static volatile int s_theme_pending = -1;
static volatile bool s_rot_en = true;
static volatile float s_rot_sec = DEFAULT_ROTATE_SEC;
static volatile int64_t s_rot_t0;

/* ---------- M3：食物 / 惊鱼 / 暂停 / NVS ---------- */
typedef struct {
    float x, y, bx, vy, phase, age;
    bool alive;
} food_t;

static food_t s_food[MAX_FOOD];
static int s_food_eaten;
static float s_scare_x = 180.0f, s_scare_y = 180.0f, s_scare_t;
/* ---------- M3.12 触摸反馈状态 ---------- */
static bool  s_tf_down;                 /* 手指按住中 */
static float s_tf_x, s_tf_y;            /* 当前触点（屏幕像素） */
static float s_tf_hold;                 /* 已按住时长（s） */
static bool  s_tf_rip;                  /* 抬指水波活跃 */
static float s_tf_rx, s_tf_ry, s_tf_rt; /* 抬指位置与经过时间 */
static int   s_tf_kind;                 /* 0=点按 1=切背景 2=长按 3=切内容 4=双击惊鱼 */
static float s_tf_anim;                 /* 呼吸相位（按真实时间走，暂停也动） */
/* ---------- M3.13 HUD 名称提示条 ---------- */
#define HUD_SEC 1.2f
static char  s_hud_text[64];
static bool  s_hud_on;
static float s_hud_t;
static bool s_paused;
static bool s_render_on = true; /* 诊断用：false 时 ts_step 直接返回 */
static bool s_cfg_ready; /* ts_init 完成前不写 NVS */

/* ---------- M3.14 内容 / 时钟 / 时间源 ---------- */
typedef struct {
    const char *id;
    const char *name;
} content_desc_t;
static const content_desc_t k_contents[] = {{"aquarium", "水族馆"}, {"clock", "时钟"}};
#define N_CONTENTS ((int)(sizeof(k_contents) / sizeof(k_contents[0])))
#define CONTENT_CLOCK 1
#define TIME_MIN_VALID 1735689600LL /* 2025-01-01 00:00:00 UTC */
#define TIME_MAX_VALID 4102444800LL /* 2100-01-01 00:00:00 UTC */
#define TZ_OFF_SEC (8 * 3600)       /* 本地时区固定 UTC+8（纯算术换算，不依赖 newlib TZ） */
#define EPOCH_SAVE_MS 300000        /* 运行中 epoch 落盘节流（5 分钟） */
#define CLK_DIM256 118              /* 时钟页背景压暗系数（约 0.46） */

static int s_content; /* 0=aquarium 1=clock */
static int s_cstyle;  /* 0..CLK_STYLE_COUNT-1 */
static bool s_ctod = true; /* 时钟页背景昼夜跟随真实时间 */
static volatile int s_content_pending = -1;
static volatile int s_cstyle_pending = -1;
static bool s_clk_need_bake;
static int s_clk_baked_style = -1;
static int s_clk_baked_yday = -2;
static bool s_time_valid;
static int64_t s_epoch_save_ms;
static bool s_vtod_saved;
static float s_vtod;
static int s_clk_bakes;
static uint16_t *s_clk_base; /* 时钟页压暗后的静态背景缓存（PSRAM，省去切表盘/跨日时重建整屏） */
static int s_clk_base_theme = -1;
static int s_clk_base_lvl = -1;
static int s_clk_hh = 10, s_clk_mm = 10, s_clk_ss = 0;
static int s_clk_last_hh = -1, s_clk_last_mm = -1, s_clk_last_ss = -1;

static void cfg_save(void);

/* ---------- 小工具 ---------- */
int ts_imin(int a, int b)
{
    return a < b ? a : b;
}

int ts_imax(int a, int b)
{
    return a > b ? a : b;
}

uint32_t ts_rnd32(void)
{
    uint32_t x = ts_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    ts_rng = x;
    return x;
}

float ts_frand(void)
{
    return (float)(ts_rnd32() & 0xFFFFu) / 65535.0f;
}

int ts_irand(int n)
{
    return (int)(ts_rnd32() % (uint32_t)n);
}

/* ---------- 鱼水域判定 ---------- */
bool ts_zone_ok(float x, float y, float margin)
{
    float dx = x - (float)TS_W * 0.5f;
    float dy = y - (float)TS_H * 0.5f;
    float r = 172.0f - margin;
    if (dx * dx + dy * dy > r * r) {
        return false; /* 圆形屏可见区之外 */
    }
    if (s_zone && s_zone_n >= 3) {
        int inside = 0;
        int j = s_zone_n - 1;
        for (int i = 0; i < s_zone_n; i++) {
            float xi = s_zone[i * 2];
            float yi = s_zone[i * 2 + 1];
            float xj = s_zone[j * 2];
            float yj = s_zone[j * 2 + 1];
            if (((yi > y) != (yj > y)) && (x < (xj - xi) * (y - yi) / (yj - yi) + xi)) {
                inside = !inside;
            }
            j = i;
        }
        return inside != 0;
    }
    return x >= ts_fish_xmin + margin && x <= ts_fish_xmax - margin &&
           y >= ts_fish_ymin + margin && y <= ts_fish_ymax - margin;
}

bool ts_zone_sample(float margin, float *ox, float *oy)
{
    float x0 = ts_fish_xmin + margin;
    float x1 = ts_fish_xmax - margin;
    float y0 = ts_fish_ymin + margin;
    float y1 = ts_fish_ymax - margin;
    if (x1 <= x0 || y1 <= y0) {
        return false;
    }
    for (int i = 0; i < 24; i++) {
        float x = x0 + ts_frand() * (x1 - x0);
        float y = y0 + ts_frand() * (y1 - y0);
        if (ts_zone_ok(x, y, margin)) {
            *ox = x;
            *oy = y;
            return true;
        }
    }
    return false;
}

uint16_t ts_rgb565i(int r, int g, int b)
{
    if (r < 0) {
        r = 0;
    } else if (r > 255) {
        r = 255;
    }
    if (g < 0) {
        g = 0;
    } else if (g > 255) {
        g = 255;
    }
    if (b < 0) {
        b = 0;
    } else if (b > 255) {
        b = 255;
    }
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

uint16_t ts_dim565(uint16_t c, int b256)
{
    if (b256 >= 256) {
        return c;
    }
    if (b256 < 8) {
        b256 = 8;
    }
    uint32_t r = (uint32_t)((c >> 11) & 0x1F) * (uint32_t)b256 >> 8;
    uint32_t g = (uint32_t)((c >> 5) & 0x3F) * (uint32_t)b256 >> 8;
    uint32_t bl = (uint32_t)(c & 0x1F) * (uint32_t)b256 >> 8;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

uint32_t ts_hash2(int x, int y)
{
    uint32_t h = (uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u;
    h ^= h >> 13;
    h *= 1274126177u;
    h ^= h >> 16;
    return h;
}

float ts_wsinf(float a)
{
    a -= 6.28318530718f * floorf(a * 0.159154943092f);
    return sinf(a);
}

/* ---------- 主题共用工具 ---------- */
int ts_lvl_to_b256(int lvl)
{
    int v = (int)((0.32f + 0.68f * (float)lvl / 31.0f) * 256.0f + 0.5f);
    return v > 256 ? 256 : v;
}

bool ts_bg_load_asset(const char *asset, int lvl)
{
    int w = 0, h = 0;
    const uint16_t *img = asset ? ta_map(asset, &w, &h) : NULL;
    if (!img || w != TS_W || h != TS_H) {
        return false;
    }
    int b256 = ts_lvl_to_b256(lvl);
    if (b256 >= 256) {
        memcpy(ts_bg, img, (size_t)TS_W * TS_H * 2);
    } else {
        for (size_t i = 0; i < (size_t)TS_W * TS_H; i++) {
            ts_bg[i] = ts_dim565(img[i], b256);
        }
    }
    return true;
}

void ts_bg_add_glow(int cx, int cy, int r, float k, float dr, float dg, float db)
{
    if (r <= 0 || k <= 0.0f) {
        return;
    }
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
            int nr = r0 + (int)(dr * kk);
            int ng = g0 + (int)(dg * kk);
            int nb = b0 + (int)(db * kk);
            if (nr > 31) {
                nr = 31;
            }
            if (ng > 63) {
                ng = 63;
            }
            if (nb > 31) {
                nb = 31;
            }
            ts_bg[(size_t)y * TS_W + x] = (uint16_t)((nr << 11) | (ng << 5) | nb);
        }
    }
}

void ts_put_px(int x, int y, uint16_t c)
{
    if ((unsigned)x < (unsigned)TS_W && (unsigned)y < (unsigned)TS_H) {
        ts_fb[(size_t)y * TS_W + x] = c;
    }
}

/* ---------- 昼夜 ---------- */
/* 昼夜亮度 0.32(深夜) .. 1.0(正午) */
static float b_of_tod(float tod)
{
    float c = cosf(2.0f * TS_PI * (tod - 0.5f));
    return 0.32f + 0.68f * (0.5f + 0.5f * c);
}

static int dim256(void)
{
    int v = (int)(b_of_tod(s_tod) * 256.0f + 0.5f);
    if (v > 256) {
        v = 256;
    }
    return v;
}

/* ---------- 脏区 ---------- */
void ts_add_rect(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    tr_mark_dirty(x, y, w, h);
    if (s_ncur < MAX_RECTS) {
        s_cur[s_ncur].x = (int16_t)x;
        s_cur[s_ncur].y = (int16_t)y;
        s_cur[s_ncur].w = (int16_t)w;
        s_cur[s_ncur].h = (int16_t)h;
        s_ncur++;
    } else {
        s_overflow = true;
    }
}

static void restore_rect(const rect_t *r)
{
    int xa = ts_imax((int)r->x, 0);
    int xb = ts_imin((int)r->x + (int)r->w - 1, TS_W - 1);
    int ya = ts_imax((int)r->y, 0);
    int yb = ts_imin((int)r->y + (int)r->h - 1, TS_H - 1);
    if (xa > xb || ya > yb) {
        return;
    }
    size_t bytes = (size_t)(xb - xa + 1) * 2;
    for (int y = ya; y <= yb; y++) {
        memcpy(&ts_fb[(size_t)y * TS_W + xa], &ts_bg[(size_t)y * TS_W + xa], bytes);
    }
    /* 擦除区域本身也是改动，必须标脏（否则旧位置残留像素） */
    tr_mark_dirty(xa, ya, xb - xa + 1, yb - ya + 1);
}

/* ---------- 气泡（通用，数量由主题给；带深度：近大快亮、远小慢） ---------- */
typedef struct {
    float x, y, bx, vy, phase, z;
    int r;
} bubble_t;

static bubble_t s_bub[THEME_MAX_BUB];
static int s_nbub;

static void bubble_reset(bubble_t *b, bool anywhere)
{
    b->bx = 58.0f + ts_frand() * 244.0f;
    b->x = b->bx;
    if (anywhere) {
        b->y = 40.0f + ts_frand() * 250.0f;
    } else {
        float floor = (s_theme && s_theme->bubble_floor) ? s_theme->bubble_floor(b->bx) : 294.0f;
        b->y = floor - ts_frand() * 8.0f;
    }
    b->z = 0.30f + ts_frand() * 0.70f;
    b->vy = 14.0f + b->z * 26.0f + ts_frand() * 10.0f;
    b->phase = ts_frand() * 2.0f * TS_PI;
    b->r = 1 + (int)(ts_frand() * (1.2f + 1.6f * b->z));
    if (b->r > 3) {
        b->r = 3;
    }
}

static void draw_bubbles(float dt, int b256)
{
    uint16_t c_rim = ts_dim565(ts_rgb565i(186, 230, 252), 200 + b256 * 56 / 256);
    uint16_t c_hi = ts_dim565(ts_rgb565i(255, 255, 255), 210 + b256 * 46 / 256);

    for (int i = 0; i < s_nbub; i++) {
        bubble_t *b = &s_bub[i];
        b->y -= b->vy * dt;
        float par = 0.40f + 1.5f * b->z;
        b->x = b->bx + 5.0f * ts_wsinf(ts_t * 1.9f + b->phase);
        float bx_s = b->x + ts_cam_x * par;
        float by_s = b->y + ts_cam_y * par;
        float dx = bx_s - 180.0f;
        float dy = by_s - 180.0f;
        if (b->y < 26.0f || dx * dx + dy * dy > 168.0f * 168.0f) {
            bubble_reset(b, false);
            b->x = b->bx;
            continue;
        }
        int cx = (int)lroundf(bx_s);
        int cy = (int)lroundf(by_s);
        int r = b->r;
        if (r <= 1) {
            ts_put_px(cx, cy, c_hi);
            ts_put_px(cx + 1, cy, c_rim);
            ts_put_px(cx, cy + 1, c_rim);
        } else if (r == 2) {
            ts_put_px(cx - 1, cy - 1, c_hi);
            ts_put_px(cx + 1, cy - 1, c_rim);
            ts_put_px(cx - 1, cy + 1, c_rim);
            ts_put_px(cx + 1, cy + 1, c_rim);
            ts_put_px(cx, cy - 2, c_rim);
            ts_put_px(cx, cy + 2, c_rim);
            ts_put_px(cx - 2, cy, c_rim);
            ts_put_px(cx + 2, cy, c_rim);
        } else {
            /* 半径 3 空心圆环 + 左上高光点 */
            static const int8_t ring[16][2] = {
                {-3, -1}, {-3, 0}, {-3, 1}, {-2, -2}, {-2, 2}, {-1, -3}, {-1, 3},
                {0, -3}, {0, 3}, {1, -3}, {1, 3}, {2, -2}, {2, 2}, {3, -1}, {3, 0}, {3, 1}};
            for (int k = 0; k < 16; k++) {
                ts_put_px(cx + ring[k][0], cy + ring[k][1], c_rim);
            }
            ts_put_px(cx - 1, cy - 1, c_hi);
            ts_put_px(cx - 2, cy - 2, c_hi);
        }
        ts_add_rect(cx - 4, cy - 4, 9, 9);
    }
}

/* ================= M3.9 立体感 =================
 * 1) 静态层后处理（每档亮度/切主题时一次，运行时零开销）：圆形舷窗暗角、玻璃内壁高光弧、
 *    顶部斜射光柱 → 烘焙进 ts_bg，营造"透过圆舷窗看进水族箱"的体积感。
 * 2) 动态层：缓慢漂移的虚拟相机（鱼/气泡/光斑/微粒按深度视差）、焦散光斑、前后景浮游微粒。
 * 3) 鱼体：深度雾化 + 近亮远暗 + 椭圆投影（fish.c）。
 */

/* 逐像素叠加（通道截断） */
static inline void px_add(int x, int y, int ar, int ag, int ab)
{
    if ((unsigned)x >= (unsigned)TS_W || (unsigned)y >= (unsigned)TS_H) {
        return;
    }
    uint16_t c = ts_fb[(size_t)y * TS_W + x];
    int r = (int)((c >> 11) & 0x1F) + ar;
    int g = (int)((c >> 5) & 0x3F) + ag;
    int b = (int)(c & 0x1F) + ab;
    if (r > 31) {
        r = 31;
    }
    if (g > 63) {
        g = 63;
    }
    if (b > 31) {
        b = 31;
    }
    ts_fb[(size_t)y * TS_W + x] = (uint16_t)((r << 11) | (g << 5) | b);
}

/* 静态效果查找表（PSRAM，各 360x360 字节） */
static uint8_t *s_fx_vig; /* 压暗量 0..64；255=圆外 */
static uint8_t *s_fx_rim; /* 内壁高光环 0..255 */
static uint8_t *s_fx_ray; /* 顶光光柱 0..255 */
static uint8_t s_fall[257]; /* 软衰减（焦散光斑） */

static void fx_init(void)
{
    for (int i = 0; i <= 256; i++) {
        int v = ((256 - i) * (256 - i)) >> 8;
        s_fall[i] = (uint8_t)(v > 255 ? 255 : v);
    }
    size_t n = (size_t)TS_W * TS_H;
    s_fx_vig = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_fx_rim = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_fx_ray = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fx_vig || !s_fx_rim || !s_fx_ray) {
        if (s_fx_vig) {
            heap_caps_free(s_fx_vig);
        }
        if (s_fx_rim) {
            heap_caps_free(s_fx_rim);
        }
        if (s_fx_ray) {
            heap_caps_free(s_fx_ray);
        }
        s_fx_vig = NULL;
        s_fx_rim = NULL;
        s_fx_ray = NULL;
        ESP_LOGW(TAG, "fx tables alloc failed, 3D glass/rays disabled");
        return;
    }
    /* 顶部扇形光柱：5 束，自屏上方 (180,-90) 向下散开 */
    static const float beam_k[5] = {-0.62f, -0.34f, -0.04f, 0.30f, 0.58f};
    for (int y = 0; y < TS_H; y++) {
        for (int x = 0; x < TS_W; x++) {
            size_t idx = (size_t)y * TS_W + x;
            float dx = (float)x + 0.5f - 180.0f;
            float dy = (float)y + 0.5f - 180.0f;
            float r = sqrtf(dx * dx + dy * dy);
            if (r > 179.5f) {
                s_fx_vig[idx] = 255;
                s_fx_rim[idx] = 0;
                s_fx_ray[idx] = 0;
                continue;
            }
            /* 暗角：r 112 → 180 平滑加深 */
            float t = (r - 112.0f) / 68.0f;
            if (t < 0.0f) {
                t = 0.0f;
            } else if (t > 1.0f) {
                t = 1.0f;
            }
            s_fx_vig[idx] = (uint8_t)(t * t * 64.0f + 0.5f);
            /* 玻璃内壁高光环：r 165.5..179.8，左上最亮、右下弱反光 */
            float hr = 0.0f;
            if (r > 165.5f) {
                float band = sinf(TS_PI * (r - 165.5f) / 14.3f);
                if (band < 0.0f) {
                    band = 0.0f;
                }
                float c = cosf(atan2f(dy, dx) + 2.356f); /* 朝左上（-135°）为正 */
                float d1 = c > 0.0f ? c : 0.0f;
                d1 = d1 * d1 * d1;
                float d2 = c < 0.0f ? -c : 0.0f;
                d2 = d2 * d2 * d2 * d2;
                d2 = d2 * d2;
                hr = band * (0.62f * d1 + 0.20f * d2);
            }
            s_fx_rim[idx] = (uint8_t)(hr * 255.0f + 0.5f);
            /* 光柱：越往下越宽越淡 */
            float fy = (float)y + 90.0f;
            float hw = 8.0f + 0.085f * fy;
            float sum = 0.0f;
            for (int k = 0; k < 5; k++) {
                float xc = 180.0f + beam_k[k] * fy;
                float dd = fabsf((float)x + 0.5f - xc) / hw;
                if (dd < 1.0f) {
                    float q = 1.0f - dd;
                    sum += q * q;
                }
            }
            float vf = 1.0f - (float)y / 330.0f;
            if (vf < 0.0f) {
                vf = 0.0f;
            }
            if (sum > 1.0f) {
                sum = 1.0f;
            }
            s_fx_ray[idx] = (uint8_t)(sum * vf * 255.0f + 0.5f);
        }
    }
}

/* 遍历静态层应用舷窗/光柱：每次重建背景后调用 */
static void bg_finish(int lvl)
{
    if (!s_fx_vig || !s_theme) {
        return;
    }
    int glass = s_theme->glass;
    int rays = s_theme->rays;
    if (glass <= 0 && rays <= 0) {
        return;
    }
    float bf = (float)lvl / 31.0f;
    int vig_gain = (int)((float)glass * (0.85f + 0.35f * (1.0f - bf)) * 2.56f + 0.5f); /* Q8 */
    int rim_g = (int)((float)glass * 14.0f * (0.70f + 0.30f * bf) / 100.0f + 0.5f);
    int rim_r = (int)((float)glass * 8.0f * (0.70f + 0.30f * bf) / 100.0f + 0.5f);
    int rim_b = (int)((float)glass * 10.0f * (0.70f + 0.30f * bf) / 100.0f + 0.5f);
    int ray_g = (int)((float)rays * 15.0f * (0.45f + 0.55f * bf) / 100.0f + 0.5f);
    int ray_r = (int)((float)rays * 8.0f * (0.45f + 0.55f * bf) / 100.0f + 0.5f);
    int ray_b = (int)((float)rays * 11.0f * (0.45f + 0.55f * bf) / 100.0f + 0.5f);
    for (int y = 0; y < TS_H; y++) {
        size_t base = (size_t)y * TS_W;
        uint16_t *row = &ts_bg[base];
        for (int x = 0; x < TS_W; x++) {
            int v = s_fx_vig[base + x];
            if (v == 255) {
                continue;
            }
            uint16_t c = row[x];
            int r = (int)((c >> 11) & 0x1F);
            int g = (int)((c >> 5) & 0x3F);
            int b = (int)(c & 0x1F);
            if (glass > 0) {
                int mul = 256 - ((v * vig_gain) >> 8);
                if (mul < 150) {
                    mul = 150;
                }
                r = (r * mul) >> 8;
                g = (g * mul) >> 8;
                b = (b * mul) >> 8;
                int h = s_fx_rim[base + x];
                if (h) {
                    r += (h * rim_r) >> 8;
                    g += (h * rim_g) >> 8;
                    b += (h * rim_b) >> 8;
                }
            }
            if (rays > 0) {
                int q = s_fx_ray[base + x];
                if (q) {
                    r += (q * ray_r) >> 8;
                    g += (q * ray_g) >> 8;
                    b += (q * ray_b) >> 8;
                }
            }
            if (r > 31) {
                r = 31;
            }
            if (g > 63) {
                g = 63;
            }
            if (b > 31) {
                b = 31;
            }
            row[x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

/* ---------- 焦散光斑：几条扁椭圆柔光在水域中缓慢游走 ---------- */
#define N_CAUS 3
typedef struct {
    float bx, by, ax, ay, w1, w2, ph;
    int rx, ry;
} caus_t;
static caus_t s_caus[N_CAUS];

static void caus_init(void)
{
    for (int i = 0; i < N_CAUS; i++) {
        caus_t *c = &s_caus[i];
        c->rx = 16 + ts_irand(14);
        c->ry = (c->rx * 40) / 100;
        if (c->ry < 6) {
            c->ry = 6;
        }
        float x0 = ts_fish_xmin + (float)c->rx + 6.0f;
        float x1 = ts_fish_xmax - (float)c->rx - 6.0f;
        if (x1 < x0) {
            x0 = x1 = (ts_fish_xmin + ts_fish_xmax) * 0.5f;
        }
        float y0 = ts_fish_ymin + (float)c->ry + 8.0f;
        float y1 = ts_fish_ymin + (ts_fish_ymax - ts_fish_ymin) * 0.78f;
        if (y1 < y0) {
            y1 = y0;
        }
        c->bx = x0 + ts_frand() * (x1 - x0);
        c->by = y0 + ts_frand() * (y1 - y0);
        c->ax = 12.0f + ts_frand() * 20.0f;
        c->ay = 7.0f + ts_frand() * 12.0f;
        c->w1 = 0.12f + ts_frand() * 0.16f;
        c->w2 = 0.10f + ts_frand() * 0.14f;
        c->ph = ts_frand() * 2.0f * TS_PI;
    }
}

static void draw_caustic(int b256)
{
    int strength = s_theme ? s_theme->caustic : 0;
    if (strength <= 0) {
        return;
    }
    float bf = (float)b256 / 256.0f;
    int A = (int)((float)strength * (0.30f + 0.70f * bf));
    if (A <= 0) {
        return;
    }
    for (int i = 0; i < N_CAUS; i++) {
        const caus_t *c = &s_caus[i];
        float cx = c->bx + c->ax * ts_wsinf(c->w1 * ts_t + c->ph) + ts_cam_x * 0.5f;
        float cy = c->by + c->ay * ts_wsinf(c->w2 * ts_t + c->ph * 1.7f) + ts_cam_y * 0.5f;
        int cxi = (int)lroundf(cx);
        int cyi = (int)lroundf(cy);
        /* 俯视透视：光斑越靠画面下方越近 → 更大更圆 */
        float kf = 0.80f + 0.40f * (float)cyi / 360.0f;
        int rx = (int)((float)c->rx * kf);
        int ry = (int)((float)c->ry * kf);
        if (rx < 5) {
            rx = 5;
        }
        if (ry < 3) {
            ry = 3;
        }
        int xa = cxi - rx, xb = cxi + rx, ya = cyi - ry, yb = cyi + ry;
        if (xb < 0 || yb < 0 || xa > TS_W - 1 || ya > TS_H - 1) {
            continue;
        }
        ts_add_rect(xa - 1, ya - 1, (xb - xa) + 3, (yb - ya) + 3);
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
        int qx = (int)(65536.0f / ((float)rx * (float)rx));
        int qy = (int)(65536.0f / ((float)ry * (float)ry));
        for (int py = ya; py <= yb; py++) {
            int dy = py - cyi;
            int qyb = (dy * dy * qy) >> 8;
            if (qyb >= 256) {
                continue;
            }
            uint16_t *row = &ts_fb[(size_t)py * TS_W];
            for (int px = xa; px <= xb; px++) {
                int dx = px - cxi;
                int q = qyb + ((dx * dx * qx) >> 8);
                if (q >= 256) {
                    continue;
                }
                int a = (s_fall[q] * A) >> 8;
                if (a <= 0) {
                    continue;
                }
                uint16_t col = row[px];
                int r = (int)((col >> 11) & 0x1F) + ((a * 11) >> 8);
                int g = (int)((col >> 5) & 0x3F) + ((a * 21) >> 8);
                int b = (int)(col & 0x1F) + ((a * 16) >> 8);
                if (r > 31) {
                    r = 31;
                }
                if (g > 63) {
                    g = 63;
                }
                if (b > 31) {
                    b = 31;
                }
                row[px] = (uint16_t)((r << 11) | (g << 5) | b);
            }
        }
    }
}

/* ================= M3.10 前景遮挡层 + 俯视透视 =================
 * 前景剪影画在所有动态元素之后（鱼、微粒之上），近景视差大于最近处的鱼，
 * 水草/珊瑚/冰棱/芦苇像贴近玻璃，鱼从其后方游过被遮挡；柔边半透明模拟失焦。
 * 纵向透视：鱼/焦散/波光随画面 y 变化（上远下近），水面波光带按透视间距排布。 */

static float s_fg_dx, s_fg_dy; /* 近景视差偏移（ts_step 每帧更新，幅度大于最近鱼） */

/* 慢层脏区列表：前景与波光移动很慢（<4px/s），若每帧整块推屏会吃掉大量 QSPI 带宽。
 * 做法：每帧仍把前景/波光画进 fb（保证与鱼/气泡的遮挡关系正确），但只在位移累积到
 * 阈值（前景 0.22s / 波光 0.10s）时才把 上次已推范围 与 当前范围 标脏推屏；
 * 每帧绘制前把上帧慢层各元素范围从 ts_bg 静默还原（不标脏），避免半透明重复叠加。
 * 用矩形列表而非单一外包框：左右两侧前景分别记账，避免合成一个横跨全屏的大矩形。 */
#define MAX_SLOW 32
typedef struct {
    rect_t r[MAX_SLOW];
    int n;
} slowlist_t;

static slowlist_t s_slow;       /* 当前帧累积（fx_dirty 写入） */
static slowlist_t s_fg_last;    /* 上帧前景实际绘制范围（每帧静默还原） */
static slowlist_t s_rip_last;   /* 上帧波光实际绘制范围 */
static slowlist_t s_fg_pushed;  /* 上次已标脏推屏的前景范围 */
static slowlist_t s_rip_pushed; /* 上次已标脏推屏的波光范围 */
static bool s_fg_have, s_rip_have;
static float s_fg_acc, s_rip_acc;

/* 慢层绘制期间的脏区记录：只写入 s_slow，不直接标脏 */
static inline void fx_dirty(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    if (s_slow.n < MAX_SLOW) {
        rect_t *r = &s_slow.r[s_slow.n++];
        r->x = (int16_t)x;
        r->y = (int16_t)y;
        r->w = (int16_t)w;
        r->h = (int16_t)h;
    } else {
        /* 溢出：并进最后一个矩形 */
        rect_t *r = &s_slow.r[MAX_SLOW - 1];
        int x0 = ts_imin((int)r->x, x);
        int y0 = ts_imin((int)r->y, y);
        int x1 = ts_imax((int)r->x + (int)r->w, x + w);
        int y1 = ts_imax((int)r->y + (int)r->h, y + h);
        r->x = (int16_t)x0;
        r->y = (int16_t)y0;
        r->w = (int16_t)(x1 - x0);
        r->h = (int16_t)(y1 - y0);
    }
}

/* 把一组矩形范围从 ts_bg 静默还原（不标脏） */
static void slow_restore(const slowlist_t *l)
{
    for (int i = 0; i < l->n; i++) {
        const rect_t *r = &l->r[i];
        int x0 = ts_imax((int)r->x, 0);
        int x1 = ts_imin((int)r->x + (int)r->w - 1, TS_W - 1);
        int y0 = ts_imax((int)r->y, 0);
        int y1 = ts_imin((int)r->y + (int)r->h - 1, TS_H - 1);
        if (x0 > x1 || y0 > y1) {
            continue;
        }
        size_t bytes = (size_t)(x1 - x0 + 1) * 2;
        for (int y = y0; y <= y1; y++) {
            memcpy(&ts_fb[(size_t)y * TS_W + x0], &ts_bg[(size_t)y * TS_W + x0], bytes);
        }
    }
}

static void slow_mark_dirty(const slowlist_t *l)
{
    for (int i = 0; i < l->n; i++) {
        const rect_t *r = &l->r[i];
        ts_add_rect(r->x, r->y, r->w, r->h);
    }
}

/* 节流标脏：上次已推范围（擦掉旧前景/旧波光位置）与当前范围一起标脏 */
static void slow_push(slowlist_t *pushed, bool *have, const slowlist_t *cur)
{
    if (*have) {
        slow_mark_dirty(pushed);
    }
    slow_mark_dirty(cur);
    *pushed = *cur;
    *have = true;
}

/* 快速正弦（最大误差 ~0.5%）：前景摆动/波光只需视觉连续；libm sinf 每次约 1~2µs，
 * 前景逐行摆动 + 波光逐列调用会把 step 拖慢数毫秒，这里改用多项式近似。 */
static inline float fg_fsin(float a)
{
    a -= 6.28318530718f * floorf(a * 0.159154943092f); /* → [0, 2π) */
    if (a > 3.14159265f) {
        a -= 6.28318530718f; /* → [-π, π) */
    }
    float sgn = 1.0f;
    if (a < 0.0f) {
        a = -a;
        sgn = -1.0f;
    }
    if (a > 1.5707963f) {
        a = 3.14159265f - a; /* 折到 [0, π/2] */
    }
    float x2 = a * a;
    return sgn * a * (1.0f - x2 * (0.16666667f - x2 * 0.00833333f));
}

/* 565 通道线性插值（u8 0..256） */
static inline uint16_t fg_mix565(uint16_t a, uint16_t b, int u8)
{
    int r = ((((a >> 11) & 0x1F) * (256 - u8)) + (((b >> 11) & 0x1F) * u8)) >> 8;
    int g = ((((a >> 5) & 0x3F) * (256 - u8)) + (((b >> 5) & 0x3F) * u8)) >> 8;
    int bl = (((a & 0x1F) * (256 - u8)) + ((b & 0x1F) * u8)) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

/* 柔边 alpha 混合（a 0..256） */
static inline void fg_blend(uint16_t *row, int x, uint16_t c, int a)
{
    if ((unsigned)x >= (unsigned)TS_W || a <= 0) {
        return;
    }
    if (a >= 256) {
        row[x] = c;
        return;
    }
    int ia = 256 - a;
    uint16_t d = row[x];
    int r = ((((d >> 11) & 0x1F) * ia) + (((c >> 11) & 0x1F) * a)) >> 8;
    int g = ((((d >> 5) & 0x3F) * ia) + (((c >> 5) & 0x3F) * a)) >> 8;
    int b = (((d & 0x1F) * ia) + ((c & 0x1F) * a)) >> 8;
    row[x] = (uint16_t)((r << 11) | (g << 5) | b);
}

/* 叶/草带：自底 (bx,by) 向上长 h；底宽 w0（0.78h 后收圆尖）；c0→c1 底到尖渐变；
 * bend 弯曲、sway·u^1.5·sin(freq·t+phase-k·u) 摆动；rim>0 时左侧叠受光细边 rimc */
void ts_fg_blade(float bx, float by, float h, float w0, float bend, float sway, float freq, float phase, float k,
                 uint16_t c0, uint16_t c1, int a_max, float rim, uint16_t rimc)
{
    if (h < 2.0f || w0 < 0.5f) {
        return;
    }
    bx += s_fg_dx;
    by += s_fg_dy;
    int y0 = (int)floorf(by - h);
    int y1 = (int)ceilf(by);
    if (y0 < 0) {
        y0 = 0;
    }
    if (y1 > TS_H - 1) {
        y1 = TS_H - 1;
    }
    if (y0 > y1) {
        return;
    }
    int minx = TS_W, maxx = -1;
    for (int y = y0; y <= y1; y++) {
        float u = (by - (float)y) / h;
        if (u < 0.0f || u > 1.0f) {
            continue;
        }
        float cx = bx + bend * u * u + sway * u * sqrtf(u) * fg_fsin(freq * ts_t + phase - k * u);
        float hw;
        if (u < 0.78f) {
            hw = w0 * (1.0f - 0.22f * u);
        } else {
            float v = (u - 0.78f) / 0.22f;
            hw = w0 * 0.8296f * sqrtf(1.0f - v * v);
        }
        if (hw < 0.15f) {
            continue;
        }
        uint16_t col = fg_mix565(c0, c1, (int)(u * 256.0f));
        int a_row = (int)((float)a_max * (0.78f + 0.22f * u));
        int xa = (int)floorf(cx - hw);
        int xb = (int)ceilf(cx + hw);
        if (xa < 0) {
            xa = 0;
        }
        if (xb > TS_W - 1) {
            xb = TS_W - 1;
        }
        if (xa > xb) {
            continue;
        }
        if (xa < minx) {
            minx = xa;
        }
        if (xb > maxx) {
            maxx = xb;
        }
        uint16_t *row = &ts_fb[(size_t)y * TS_W];
        for (int x = xa; x <= xb; x++) {
            float dx = (float)x - cx;
            float ad = fabsf(dx);
            float e = (hw - ad) * 0.625f; /* 柔边 1.6px */
            if (e <= 0.0f) {
                continue;
            }
            if (e > 1.0f) {
                e = 1.0f;
            }
            fg_blend(row, x, col, (int)((float)a_row * e));
            if (rim > 0.0f && dx <= -hw + 2.0f) {
                float rw = (-hw + 2.0f - dx) * 0.5f;
                if (rw > 1.0f) {
                    rw = 1.0f;
                }
                rw = rw * 0.60f + 0.40f * e;
                fg_blend(row, x, rimc, (int)((float)a_max * rim * (0.55f + 0.45f * u) * rw));
            }
        }
    }
    if (maxx >= minx) {
        fx_dirty(minx - 1, y0, maxx - minx + 3, y1 - y0 + 1);
    }
}

/* 冰棱/晶柱：底 (bx,by) → 尖 (tx,ty)，底半宽 w0 → 0；左侧受光面 c_lit（×a_lit），右侧背光面 c_dark */
void ts_fg_shard(float bx, float by, float tx, float ty, float w0, uint16_t c_lit, uint16_t c_dark,
                 int a_max, float a_lit)
{
    if (by <= ty + 1.0f || w0 < 0.5f) {
        return;
    }
    bx += s_fg_dx;
    tx += s_fg_dx;
    by += s_fg_dy;
    ty += s_fg_dy;
    int y0 = (int)floorf(ty);
    int y1 = (int)ceilf(by);
    if (y0 < 0) {
        y0 = 0;
    }
    if (y1 > TS_H - 1) {
        y1 = TS_H - 1;
    }
    if (y0 > y1) {
        return;
    }
    int minx = TS_W, maxx = -1;
    for (int y = y0; y <= y1; y++) {
        float u = (by - (float)y) / (by - ty);
        if (u < 0.0f || u > 1.0f) {
            continue;
        }
        float cx = bx + (tx - bx) * u;
        float ht = 1.0f - u;
        float hw = w0 * sqrtf(ht) * (0.55f + 0.45f * ht); /* ≈ (1-u)^0.7，避免 powf */
        if (hw < 0.2f) {
            continue;
        }
        int xa = (int)floorf(cx - hw);
        int xb = (int)ceilf(cx + hw);
        if (xa < 0) {
            xa = 0;
        }
        if (xb > TS_W - 1) {
            xb = TS_W - 1;
        }
        if (xa > xb) {
            continue;
        }
        if (xa < minx) {
            minx = xa;
        }
        if (xb > maxx) {
            maxx = xb;
        }
        uint16_t *row = &ts_fb[(size_t)y * TS_W];
        for (int x = xa; x <= xb; x++) {
            float dx = (float)x - cx;
            float ad = fabsf(dx);
            if (ad > hw) {
                continue;
            }
            float e = (hw - ad) * 0.625f;
            if (e > 1.0f) {
                e = 1.0f;
            }
            int lit = dx < 0.0f;
            uint16_t col = lit ? c_lit : c_dark;
            float af = lit ? ((float)a_max * a_lit * (1.0f - 0.35f * u))
                           : ((float)a_max * (0.95f - 0.30f * u));
            fg_blend(row, x, col, (int)(af * e));
        }
    }
    if (maxx >= minx) {
        fx_dirty(minx - 1, y0, maxx - minx + 3, y1 - y0 + 1);
    }
}

static inline float fg_bez_y(float y0, float y1, float y2, float u)
{
    float v = 1.0f - u;
    return v * v * y0 + 2.0f * v * u * y1 + u * u * y2;
}

/* 二次贝塞尔细长条（芦苇/枝条/珊瑚臂）：y 单调，按行扫描；w0→w1 粗细、a0→a1 透明度；
 * wave·u^1.5·sin(freq·t+phase-2u) 横向摆动；rim>0 左侧受光细边 */
void ts_fg_ribbon(float x0, float y0, float x1, float y1, float x2, float y2, float w0, float w1,
                  uint16_t col, int a0, int a1, float wave, float freq, float phase, float rim, uint16_t rimc)
{
    x0 += s_fg_dx;
    x1 += s_fg_dx;
    x2 += s_fg_dx;
    y0 += s_fg_dy;
    y1 += s_fg_dy;
    y2 += s_fg_dy;
    if (fabsf(y2 - y0) < 2.0f) {
        return;
    }
    int inc = (y2 > y0);
    float ytop = (y0 < y2) ? y0 : y2;
    float ybot = (y0 < y2) ? y2 : y0;
    int ya = (int)ceilf(ytop);
    int yb = (int)floorf(ybot);
    if (ya < 0) {
        ya = 0;
    }
    if (yb > TS_H - 1) {
        yb = TS_H - 1;
    }
    if (ya > yb) {
        return;
    }
    /* 斜段横向加宽（保持法向粗细）：用弦斜率近似 */
    float slope = fabsf(x2 - x0) / (fabsf(y2 - y0) + 1e-3f);
    float slant = sqrtf(1.0f + slope * slope);
    if (slant > 1.6f) {
        slant = 1.6f;
    }
    int minx = TS_W, maxx = -1;
    for (int y = ya; y <= yb; y++) {
        float target = (float)y + 0.5f;
        float lo = 0.0f, hi = 1.0f;
        for (int it = 0; it < 9; it++) {
            float mid = 0.5f * (lo + hi);
            float ym = fg_bez_y(y0, y1, y2, mid);
            if (inc ? (ym < target) : (ym > target)) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        float u = 0.5f * (lo + hi);
        float v = 1.0f - u;
        float cx = v * v * x0 + 2.0f * v * u * x1 + u * u * x2 +
                   wave * u * sqrtf(u) * fg_fsin(freq * ts_t + phase - 2.0f * u);
        float hw = 0.5f * (w0 + (w1 - w0) * u) * slant;
        if (hw < 0.15f) {
            continue;
        }
        int a_row = (int)((float)a0 + (float)(a1 - a0) * u);
        int xa = (int)floorf(cx - hw);
        int xb = (int)ceilf(cx + hw);
        if (xa < 0) {
            xa = 0;
        }
        if (xb > TS_W - 1) {
            xb = TS_W - 1;
        }
        if (xa > xb) {
            continue;
        }
        if (xa < minx) {
            minx = xa;
        }
        if (xb > maxx) {
            maxx = xb;
        }
        uint16_t *row = &ts_fb[(size_t)y * TS_W];
        for (int x = xa; x <= xb; x++) {
            float dx = (float)x - cx;
            float ad = fabsf(dx);
            float e = (hw - ad) * 0.833f; /* 柔边 1.2px */
            if (e <= 0.0f) {
                continue;
            }
            if (e > 1.0f) {
                e = 1.0f;
            }
            fg_blend(row, x, col, (int)((float)a_row * e));
            if (rim > 0.0f && dx <= -hw + 1.8f) {
                float rw = (-hw + 1.8f - dx) * 0.55f;
                if (rw > 1.0f) {
                    rw = 1.0f;
                }
                rw = rw * 0.55f + 0.45f * e;
                fg_blend(row, x, rimc, (int)((float)a_row * rim * rw));
            }
        }
    }
    if (maxx >= minx) {
        fx_dirty(minx - 1, ya, maxx - minx + 3, yb - ya + 1);
    }
}

/* 旋转软边椭圆（叶片/珊瑚尖端）：中心 alpha=a，边缘 1.2px 渐隐 */
void ts_fg_blob(float cx, float cy, float rx, float ry, float ang, uint16_t col, int a)
{
    if (rx < 0.5f || ry < 0.5f) {
        return;
    }
    cx += s_fg_dx;
    cy += s_fg_dy;
    float ca = cosf(ang), sa = sinf(ang);
    float ex = rx * fabsf(ca) + ry * fabsf(sa) + 2.0f;
    float ey = rx * fabsf(sa) + ry * fabsf(ca) + 2.0f;
    int xa = (int)floorf(cx - ex);
    int xb = (int)ceilf(cx + ex);
    int ya = (int)floorf(cy - ey);
    int yb = (int)ceilf(cy + ey);
    if (xb < 0 || yb < 0 || xa > TS_W - 1 || ya > TS_H - 1) {
        return;
    }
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
    float minr = (rx < ry) ? rx : ry;
    float inv_rx = 1.0f / (rx * rx);
    float inv_ry = 1.0f / (ry * ry);
    for (int y = ya; y <= yb; y++) {
        uint16_t *row = &ts_fb[(size_t)y * TS_W];
        float dy = (float)y - cy;
        for (int x = xa; x <= xb; x++) {
            float dx = (float)x - cx;
            float lx = dx * ca + dy * sa;
            float ly = -dx * sa + dy * ca;
            float q = lx * lx * inv_rx + ly * ly * inv_ry;
            if (q >= 1.0f) {
                continue;
            }
            float e = (1.0f - q) * minr * 0.4167f; /* (1-q)·minr/2 ≈ 到边缘距离，再 /1.2 */
            if (e > 1.0f) {
                e = 1.0f;
            }
            fg_blend(row, x, col, (int)((float)a * e));
        }
    }
    fx_dirty(xa, ya, xb - xa + 1, yb - ya + 1);
}

/* ---------- M3.12 触摸反馈：触点光环 + 抬指水波（画在最上层） ---------- */
/* 软圆环：圆心 (cx,cy)、半径 r、半厚 th、alpha a（0..255） */
static void tf_ring(float cx, float cy, float r, float th, uint16_t col, int a)
{
    if (r < 1.0f || th < 0.4f || a <= 0) {
        return;
    }
    int ix0 = (int)floorf(cx - r - th);
    int ix1 = (int)ceilf(cx + r + th);
    if (ix0 < 0) {
        ix0 = 0;
    }
    if (ix1 > TS_W - 1) {
        ix1 = TS_W - 1;
    }
    float r2 = r * r;
    float inv_th = 1.0f / th;
    for (int x = ix0; x <= ix1; x++) {
        float dx = (float)x + 0.5f - cx;
        float t = r2 - dx * dx;
        if (t < 0.0f) {
            continue;
        }
        float dy = sqrtf(t);
        for (int sgn = -1; sgn <= 1; sgn += 2) {
            float yc = cy + (float)sgn * dy;
            int ya = (int)floorf(yc - th);
            int yb = (int)ceilf(yc + th);
            if (ya < 0) {
                ya = 0;
            }
            if (yb > TS_H - 1) {
                yb = TS_H - 1;
            }
            for (int y = ya; y <= yb; y++) {
                float d = fabsf((float)y - yc) * inv_th;
                float wgt = 1.0f - d * d;
                if (wgt <= 0.0f) {
                    continue;
                }
                int ia = (int)((float)a * wgt);
                if (ia <= 0) {
                    continue;
                }
                fg_blend(&ts_fb[(size_t)y * TS_W], x, col, ia > 255 ? 255 : ia);
            }
        }
    }
}

/* 软圆点：触摸点标记 */
static void tf_dot(float cx, float cy, float rd, uint16_t col, int a)
{
    int x0 = (int)floorf(cx - rd), x1 = (int)ceilf(cx + rd);
    int y0 = (int)floorf(cy - rd), y1 = (int)ceilf(cy + rd);
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > TS_W - 1) {
        x1 = TS_W - 1;
    }
    if (y1 > TS_H - 1) {
        y1 = TS_H - 1;
    }
    float inv_r2 = 1.0f / (rd * rd);
    for (int y = y0; y <= y1; y++) {
        uint16_t *row = &ts_fb[(size_t)y * TS_W];
        float dy = (float)y - cy;
        for (int x = x0; x <= x1; x++) {
            float dx = (float)x - cx;
            float q = (dx * dx + dy * dy) * inv_r2;
            if (q >= 1.0f) {
                continue;
            }
            fg_blend(row, x, col, (int)((float)a * (1.0f - q)));
        }
    }
}

static void tf_dirty_box(float cx, float cy, float ext)
{
    int xa = (int)floorf(cx - ext), ya = (int)floorf(cy - ext);
    int xb = (int)ceilf(cx + ext), yb = (int)ceilf(cy + ext);
    if (xa < 0) {
        xa = 0;
    }
    if (ya < 0) {
        ya = 0;
    }
    if (xb > TS_W - 1) {
        xb = TS_W - 1;
    }
    if (yb > TS_H - 1) {
        yb = TS_H - 1;
    }
    if (xb >= xa && yb >= ya) {
        ts_add_rect(xa, ya, xb - xa + 1, yb - ya + 1);
    }
}

/* 逐帧绘制触摸反馈；无按压且水波已结束时零开销 */
static void draw_touch_fx(float dt)
{
    if (dt > 0.1f) {
        dt = 0.1f;
    }
    if (!s_tf_down && !s_tf_rip) {
        return;
    }
    s_tf_anim += dt;
    uint16_t c_ui = ts_dim565(ts_rgb565i(236, 250, 255), 242);
    uint16_t c_warm = ts_dim565(ts_rgb565i(255, 240, 214), 242);
    uint16_t c_cool = ts_dim565(ts_rgb565i(172, 224, 255), 242);
    uint16_t c_violet = ts_dim565(ts_rgb565i(198, 186, 255), 242);

    if (s_tf_down) {
        s_tf_hold += dt;
        float pulse = 0.5f + 0.5f * fg_fsin(s_tf_anim * 7.5f);
        float r = 11.0f + 2.2f * pulse;
        tf_dot(s_tf_x, s_tf_y, 3.8f, c_ui, 150);
        tf_ring(s_tf_x, s_tf_y, r, 1.7f, c_ui, 105 + (int)(60.0f * pulse));
        tf_ring(s_tf_x, s_tf_y, r + 5.5f, 1.2f, c_ui, 52);
        tf_dirty_box(s_tf_x, s_tf_y, r + 8.5f);
    }
    if (s_tf_rip) {
        s_tf_rt += dt;
        float T = 0.55f;
        if (s_tf_kind == 1) {
            T = 0.42f;
        } else if (s_tf_kind == 3) {
            T = 0.50f;
        } else if (s_tf_kind == 4) {
            T = 0.45f;
        }
        if (s_tf_rt >= T) {
            s_tf_rip = false;
        } else {
            float u = s_tf_rt / T;
            float om = 1.0f - u;
            float e = 1.0f - om * om; /* ease-out */
            uint16_t col = c_ui;
            float rmax = 42.0f;
            float th0 = 1.7f;
            int a0 = 185;
            if (s_tf_kind == 1) {
                col = c_cool;
                rmax = 58.0f;
                th0 = 2.3f;
                a0 = 190;
            } else if (s_tf_kind == 2) {
                col = c_warm;
                rmax = 46.0f;
                th0 = 1.9f;
                a0 = 170;
            } else if (s_tf_kind == 3) {
                col = c_violet;
                rmax = 52.0f;
                th0 = 2.0f;
                a0 = 180;
            } else if (s_tf_kind == 4) {
                col = c_cool;
                rmax = 62.0f;
                th0 = 2.4f;
                a0 = 195;
            }
            float r1 = 5.0f + rmax * e;
            float th1 = th0 * (0.55f + 0.45f * om);
            int a1 = (int)((float)a0 * om * sqrtf(om));
            tf_ring(s_tf_rx, s_tf_ry, r1, th1, col, a1);
            tf_dirty_box(s_tf_rx, s_tf_ry, r1 + th1 + 2.5f);
            float t2 = s_tf_rt - 0.10f;
            float T2 = T - 0.10f;
            if (t2 > 0.0f && t2 < T2) {
                float u2 = t2 / T2;
                float om2 = 1.0f - u2;
                float e2 = 1.0f - om2 * om2;
                float r2 = 4.0f + rmax * 0.62f * e2;
                float th2 = th0 * (0.50f + 0.40f * om2);
                int a2 = (int)((float)a0 * 0.55f * om2 * sqrtf(om2));
                tf_ring(s_tf_rx, s_tf_ry, r2, th2, col, a2);
                tf_dirty_box(s_tf_rx, s_tf_ry, r2 + th2 + 2.5f);
            }
        }
    }
}

/* ---------- M3.13 HUD：名称提示条（1.2s 淡入淡出，叠在最上层，平时零开销） ---------- */
void ts_hud_show(const char *text)
{
    if (!s_ready || !text || !text[0]) {
        s_hud_on = false;
        return;
    }
    strncpy(s_hud_text, text, sizeof(s_hud_text) - 1);
    s_hud_text[sizeof(s_hud_text) - 1] = '\0';
    s_hud_on = true;
    s_hud_t = 0.0f;
}

/* UTF-8 解码（只处理常用 1~3 字节，非法字节按占位符跳过） */
static uint32_t hud_utf8_next(const char **pp)
{
    const unsigned char *p = (const unsigned char *)*pp;
    uint32_t cp;
    if (p[0] < 0x80) {
        cp = p[0];
        *pp += 1;
    } else if ((p[0] & 0xE0) == 0xC0 && p[1]) {
        cp = ((uint32_t)(p[0] & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
        *pp += 2;
    } else if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2]) {
        cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) |
             (uint32_t)(p[2] & 0x3F);
        *pp += 3;
    } else {
        cp = 0xFFFD;
        *pp += 1;
    }
    return cp;
}

static int hud_text_width(const char *text)
{
    int w = 0;
    const char *p = text;
    while (*p) {
        uint32_t cp = hud_utf8_next(&p);
        const hud_glyph_t *g = hud_glyph((uint16_t)cp);
        w += g ? g->adv : 8;
    }
    return w;
}

static void hud_draw(float dt)
{
    if (!s_hud_on) {
        return;
    }
    if (dt > 0.1f) {
        dt = 0.1f;
    }
    s_hud_t += dt;
    if (s_hud_t >= HUD_SEC) {
        s_hud_on = false;
        return;
    }
    float a = 1.0f;
    if (s_hud_t < 0.10f) {
        a = s_hud_t / 0.10f;
    }
    float rem = HUD_SEC - s_hud_t;
    if (rem < 0.30f) {
        a = rem / 0.30f;
    }
    if (a <= 0.0f) {
        return;
    }
    if (a > 1.0f) {
        a = 1.0f;
    }

    int tw = hud_text_width(s_hud_text);
    if (tw <= 0) {
        return;
    }
    int h = 24;
    int w = tw + 20;
    if (w > 300) {
        w = 300;
    }
    int x0 = (TS_W - w) / 2;
    int y0 = 296 - h / 2;
    const float r = (float)h * 0.5f; /* 胶囊形 */
    uint16_t c_pill = ts_rgb565i(8, 20, 26);
    int a_pill = (int)(168.0f * a);
    for (int y = y0; y < y0 + h; y++) {
        uint16_t *row = &ts_fb[(size_t)y * TS_W];
        float ry = (float)y + 0.5f - (float)(y0 + h / 2);
        for (int x = x0; x < x0 + w; x++) {
            float rx = (float)x + 0.5f - (float)(x0 + w / 2);
            float qx = fabsf(rx) - ((float)w * 0.5f - r);
            float qy = fabsf(ry) - ((float)h * 0.5f - r);
            float ox = qx > 0.0f ? qx : 0.0f;
            float oy = qy > 0.0f ? qy : 0.0f;
            float sd = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0.0f) - r;
            float cov = 0.5f - sd;
            if (cov <= 0.0f) {
                continue;
            }
            if (cov > 1.0f) {
                cov = 1.0f;
            }
            fg_blend(row, x, c_pill, (int)((float)a_pill * cov));
            if (sd > -1.6f && sd < -0.2f) { /* 细描边 */
                fg_blend(row, x, ts_rgb565i(170, 200, 214), (int)(70.0f * a * cov));
            }
        }
    }
    /* 文本 */
    int tx = x0 + 10;
    int ty = y0 + (h - 16) / 2;
    uint16_t c_txt = ts_dim565(ts_rgb565i(236, 250, 255), 250);
    int a_txt = (int)(242.0f * a);
    const char *p = s_hud_text;
    while (*p) {
        uint32_t cp = hud_utf8_next(&p);
        const hud_glyph_t *g = hud_glyph((uint16_t)cp);
        if (!g) {
            tx += 8;
            continue;
        }
        if (tx + 16 <= x0 + w - 6 || g->adv <= 16) {
            for (int row = 0; row < 16; row++) {
                uint16_t bits = g->rows[row];
                if (!bits) {
                    continue;
                }
                int py = ty + row;
                if (py < y0 || py >= y0 + h) {
                    continue;
                }
                uint16_t *fbrow = &ts_fb[(size_t)py * TS_W];
                for (int col = 0; col < 16; col++) {
                    if (bits & (uint16_t)(1u << (15 - col))) {
                        int px = tx + col;
                        if (px >= x0 + 4 && px < x0 + w - 4) {
                            fg_blend(fbrow, px, c_txt, a_txt);
                        }
                    }
                }
            }
        }
        tx += g->adv;
    }
    ts_add_rect(x0 - 1, y0 - 1, w + 2, h + 2);
}

/* ---------- 顶部水面波光带：透视排布（上密下疏、上窄下宽）的波状亮带 ---------- */
static void draw_ripples(int b256)
{
    int strength = s_theme ? s_theme->ripple : 0;
    if (strength <= 0) {
        return;
    }
    float bf = (float)b256 / 256.0f;
    int S = (int)((float)strength * (0.55f + 0.45f * bf)); /* 0..100 */
    if (S <= 0) {
        return;
    }
    for (int k = 0; k < 3; k++) {
        float yk = 12.0f + 4.2f * (float)k + 3.2f * (float)k * (float)k;
        float hw = 24.0f + 20.0f * (float)k;
        float amp = 1.7f + 0.40f * (float)k;
        float kf = 0.056f - 0.008f * (float)k;
        float sp = 0.68f + 0.14f * (float)k;
        float ph = (float)k * 1.7f;
        float th = 1.15f + 0.30f * (float)k;
        float th2q = th * th * 3.24f;
        float fade = (1.0f - 0.13f * (float)k) * (float)S * (256.0f / 100.0f);
        int xa = (int)(180.0f - hw);
        int xb = (int)(180.0f + hw);
        if (xa < 0) {
            xa = 0;
        }
        if (xb > TS_W - 1) {
            xb = TS_W - 1;
        }
        int rmax = (int)ceilf(th * 1.8f);
        int minx = TS_W, maxx = -1, miny = TS_H, maxy = -1;
        for (int x = xa; x <= xb; x++) {
            float u = ((float)x - 180.0f) / hw;
            float v = 1.0f - u * u;
            if (v <= 0.0f) {
                continue;
            }
            float win = sqrtf(v) * (0.72f + 0.28f * v); /* ≈ v^0.65，避免 powf */
            float yy = yk + amp * fg_fsin((float)x * kf + ts_t * sp + ph)
                       + 0.45f * amp * fg_fsin((float)x * kf * 2.3f - ts_t * sp * 0.7f + ph * 2.1f)
                       + 2.6f * u * u;
            float a_col = win * fade;
            int py0 = (int)lroundf(yy);
            for (int dy = -rmax; dy <= rmax; dy++) {
                int py = py0 + dy;
                if (py < 0 || py > TS_H - 1) {
                    continue;
                }
                float dyf = (float)py - yy;
                float wgt = 1.0f - (dyf * dyf) / th2q;
                if (wgt <= 0.0f) {
                    continue;
                }
                int ddx = x - 180;
                int ddy = py - 180;
                if (ddx * ddx + ddy * ddy > 176 * 176) {
                    continue;
                }
                int a = (int)(a_col * wgt);
                if (a <= 1) {
                    continue;
                }
                uint16_t *row = &ts_fb[(size_t)py * TS_W];
                uint16_t c = row[x];
                int r = (int)((c >> 11) & 0x1F) + ((a * 2) >> 8);
                int g = (int)((c >> 5) & 0x3F) + ((a * 7) >> 8);
                int b = (int)(c & 0x1F) + ((a * 3) >> 8);
                if (r > 31) {
                    r = 31;
                }
                if (g > 63) {
                    g = 63;
                }
                if (b > 31) {
                    b = 31;
                }
                row[x] = (uint16_t)((r << 11) | (g << 5) | b);
                if (x < minx) {
                    minx = x;
                }
                if (x > maxx) {
                    maxx = x;
                }
                if (py < miny) {
                    miny = py;
                }
                if (py > maxy) {
                    maxy = py;
                }
            }
        }
        if (maxx >= minx) {
            fx_dirty(minx - 1, miny - 1, maxx - minx + 3, maxy - miny + 3);
        }
    }
}

/* ---------- 浮游微粒：分层景深（近大快亮 / 远小慢暗）；仅水体主题（rays>0）启用 ---------- */
#define N_MOTE_BACK  8
#define N_MOTE_FRONT 5
typedef struct {
    float x, y, z, vx, vy, ph;
} mote_t;
static mote_t s_mote[N_MOTE_BACK + N_MOTE_FRONT];

static void mote_reset(mote_t *m, int front)
{
    for (int k = 0; k < 8; k++) {
        float a = ts_frand() * 2.0f * TS_PI;
        float rr = sqrtf(ts_frand()) * 148.0f;
        m->x = 180.0f + cosf(a) * rr;
        m->y = 180.0f + sinf(a) * rr;
        if (m->x > 36.0f && m->x < 324.0f && m->y > 34.0f && m->y < 326.0f) {
            break;
        }
    }
    m->z = front ? (0.55f + ts_frand() * 0.45f) : (0.05f + ts_frand() * 0.40f);
    m->vx = (ts_frand() - 0.5f) * 7.0f;
    m->vy = (ts_frand() - 0.5f) * 6.0f;
    m->ph = ts_frand() * 2.0f * TS_PI;
}

static void motes_init(void)
{
    for (int i = 0; i < N_MOTE_BACK + N_MOTE_FRONT; i++) {
        mote_reset(&s_mote[i], i >= N_MOTE_BACK);
    }
}

static void draw_motes(bool front, float dt, int b256)
{
    if (!s_theme || s_theme->rays == 0) {
        return;
    }
    float bf = (float)b256 / 256.0f;
    float dayk = 0.40f + 0.60f * bf;
    int i0 = front ? N_MOTE_BACK : 0;
    int i1 = front ? (N_MOTE_BACK + N_MOTE_FRONT) : N_MOTE_BACK;
    for (int i = i0; i < i1; i++) {
        mote_t *m = &s_mote[i];
        if (dt > 0.0f) {
            float sp = 0.45f + 1.7f * m->z;
            m->x += m->vx * sp * dt;
            m->y += m->vy * sp * dt;
            float ddx = m->x - 180.0f;
            float ddy = m->y - 180.0f;
            if (ddx * ddx + ddy * ddy > 160.0f * 160.0f) {
                mote_reset(m, front);
            }
        }
        float par = 0.35f + 1.9f * m->z;
        int x = (int)lroundf(m->x + ts_cam_x * par);
        int y = (int)lroundf(m->y + ts_cam_y * par);
        if (x < 2 || x > TS_W - 3 || y < 2 || y > TS_H - 3) {
            continue;
        }
        float tw = 0.55f + 0.45f * ts_wsinf(ts_t * (0.6f + 0.8f * m->z) + m->ph);
        int a;
        if (front) {
            a = (int)((58.0f + 86.0f * m->z) * tw * dayk);
        } else {
            a = (int)((22.0f + 58.0f * m->z) * tw * dayk);
        }
        if (a <= 2) {
            continue;
        }
        int ar = (a * (front ? 16 : 13)) >> 8;
        int ag = (a * (front ? 24 : 21)) >> 8;
        int ab = (a * (front ? 28 : 25)) >> 8;
        px_add(x, y, ar, ag, ab);
        if (front && m->z > 0.72f) {
            int ar2 = ar >> 1, ag2 = ag >> 1, ab2 = ab >> 1;
            px_add(x + 1, y, ar2, ag2, ab2);
            px_add(x, y + 1, ar2, ag2, ab2);
            px_add(x + 1, y + 1, ar2, ag2, ab2);
        }
        ts_add_rect(x - 1, y - 1, 4, 4);
    }
}

/* ---------- M3.14 时间源（UTC epoch ↔ 本地 UTC+8，纯整数算术） ---------- */
typedef struct {
    int year, mon, mday, hh, mm, ss, yday, wday;
} clk_tm_t;

static int64_t days_from_civil(int y, int m, int d)
{
    int yy = y - (m <= 2 ? 1 : 0);
    int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
    unsigned yoe = (unsigned)(yy - (int)era * 400);
    unsigned mp = (unsigned)(m + (m > 2 ? -3 : 9));
    unsigned doy = (153u * mp + 2u) / 5u + (unsigned)d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int *y, int *m, int *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int yy = (int)yoe + (int)era * 400;
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    *d = (int)(doy - (153u * mp + 2u) / 5u + 1u);
    *m = (int)(mp < 10u ? mp + 3u : mp - 9u);
    *y = yy + (*m <= 2 ? 1 : 0);
}

static bool clk_local(clk_tm_t *out)
{
    if (!s_time_valid) {
        return false;
    }
    int64_t now = (int64_t)time(NULL);
    int64_t loc = now + TZ_OFF_SEC;
    int64_t days = loc >= 0 ? loc / 86400 : (loc - 86399) / 86400;
    int sod = (int)(loc - days * 86400);
    civil_from_days(days, &out->year, &out->mon, &out->mday);
    out->hh = sod / 3600;
    out->mm = (sod / 60) % 60;
    out->ss = sod % 60;
    int wd = (int)((days + 4) % 7);
    if (wd < 0) {
        wd += 7;
    }
    out->wday = wd;
    out->yday = (int)(days - days_from_civil(out->year, 1, 1));
    return true;
}

static bool epoch_ok(int64_t e)
{
    return e >= TIME_MIN_VALID && e < TIME_MAX_VALID;
}

static void time_persist_epoch(void)
{
    if (!s_cfg_ready || !s_time_valid) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(CFG_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_i64(h, "epoch", (int64_t)time(NULL));
    nvs_commit(h);
    nvs_close(h);
}

bool ts_time_valid(void)
{
    return s_time_valid;
}

int64_t ts_time_now(void)
{
    return s_time_valid ? (int64_t)time(NULL) : 0;
}

bool ts_time_set_epoch(int64_t epoch)
{
    if (!epoch_ok(epoch)) {
        ESP_LOGW(TAG, "time set: epoch %lld out of range (%lld..%lld)", (long long)epoch,
                 (long long)TIME_MIN_VALID, (long long)TIME_MAX_VALID);
        return false;
    }
    struct timeval tv;
    tv.tv_sec = (time_t)epoch;
    tv.tv_usec = 0;
    settimeofday(&tv, NULL);
    s_time_valid = true;
    s_epoch_save_ms = esp_timer_get_time() / 1000;
    s_clk_need_bake = true;
    s_clk_last_hh = -1;
    time_persist_epoch();
    clk_tm_t tm;
    if (clk_local(&tm)) {
        ESP_LOGI(TAG, "time set: %04d-%02d-%02d %02d:%02d:%02d CST+8 epoch=%lld", tm.year, tm.mon, tm.mday,
                 tm.hh, tm.mm, tm.ss, (long long)epoch);
    }
    return true;
}

bool ts_time_set_local(int year, int mon, int mday, int hh, int mm, int ss)
{
    if (year < 2025 || year > 2099 || mon < 1 || mon > 12 || mday < 1 || mday > 31 || hh < 0 || hh > 23 ||
        mm < 0 || mm > 59 || ss < 0 || ss > 60) {
        return false;
    }
    int64_t epoch = days_from_civil(year, mon, mday) * 86400 + (int64_t)hh * 3600 + (int64_t)mm * 60 + ss -
                    TZ_OFF_SEC;
    return ts_time_set_epoch(epoch);
}

bool ts_time_format(char *buf, int n)
{
    if (!buf || n <= 0) {
        return false;
    }
    clk_tm_t tm;
    if (!clk_local(&tm)) {
        snprintf(buf, (size_t)n, "not set (use 'time set' or tools/time_sync.py)");
        return false;
    }
    static const char *const wd[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    snprintf(buf, (size_t)n, "%04d-%02d-%02d %02d:%02d:%02d CST+8 (%s)", tm.year, tm.mon, tm.mday, tm.hh,
             tm.mm, tm.ss, wd[tm.wday % 7]);
    return true;
}

void ts_time_civil(int *year, int *mon, int *mday, int *hh, int *mm, int *ss, int *wday)
{
    clk_tm_t tm;
    if (!clk_local(&tm)) {
        if (year) {
            *year = 0;
        }
        if (mon) {
            *mon = 0;
        }
        if (mday) {
            *mday = 0;
        }
        if (hh) {
            *hh = 10;
        }
        if (mm) {
            *mm = 10;
        }
        if (ss) {
            *ss = 0;
        }
        if (wday) {
            *wday = 0;
        }
        return;
    }
    if (year) {
        *year = tm.year;
    }
    if (mon) {
        *mon = tm.mon;
    }
    if (mday) {
        *mday = tm.mday;
    }
    if (hh) {
        *hh = tm.hh;
    }
    if (mm) {
        *mm = tm.mm;
    }
    if (ss) {
        *ss = tm.ss;
    }
    if (wday) {
        *wday = tm.wday;
    }
}

/* ---------- M3.14 内容 / 表盘公开接口（只在渲染任务里生效，经 pending 传递） ---------- */
int ts_content_count(void)
{
    return N_CONTENTS;
}

const char *ts_content_id(int idx)
{
    return (idx >= 0 && idx < N_CONTENTS) ? k_contents[idx].id : "?";
}

const char *ts_content_name(int idx)
{
    return (idx >= 0 && idx < N_CONTENTS) ? k_contents[idx].name : "?";
}

int ts_content_find(const char *id)
{
    if (!id) {
        return -1;
    }
    for (int i = 0; i < N_CONTENTS; i++) {
        if (strcmp(k_contents[i].id, id) == 0) {
            return i;
        }
    }
    return -1;
}

int ts_content_idx(void)
{
    return s_content;
}

bool ts_content_is_clock(void)
{
    return s_content == CONTENT_CLOCK;
}

esp_err_t ts_content_set(int idx)
{
    if (idx < 0 || idx >= N_CONTENTS) {
        return ESP_ERR_INVALID_ARG;
    }
    s_content_pending = idx;
    return ESP_OK;
}

void ts_content_step(int dir)
{
    int cur = (s_content_pending >= 0) ? s_content_pending : s_content;
    int nxt = cur + (dir >= 0 ? 1 : -1);
    if (nxt < 0) {
        nxt += N_CONTENTS;
    }
    if (nxt >= N_CONTENTS) {
        nxt -= N_CONTENTS;
    }
    s_content_pending = nxt;
}

int ts_clock_style_count(void)
{
    return CLK_STYLE_COUNT;
}

const char *ts_clock_style_id(int idx)
{
    return clk_style_id(idx);
}

const char *ts_clock_style_name(int idx)
{
    return clk_style_name(idx);
}

int ts_clock_style_idx(void)
{
    return s_cstyle;
}

esp_err_t ts_clock_style_set(int idx)
{
    if (idx < 0 || idx >= CLK_STYLE_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    s_cstyle_pending = idx;
    return ESP_OK;
}

void ts_clock_style_step(int dir)
{
    int cur = (s_cstyle_pending >= 0) ? s_cstyle_pending : s_cstyle;
    int nxt = cur + (dir >= 0 ? 1 : -1);
    if (nxt < 0) {
        nxt += CLK_STYLE_COUNT;
    }
    if (nxt >= CLK_STYLE_COUNT) {
        nxt -= CLK_STYLE_COUNT;
    }
    s_cstyle_pending = nxt;
}

void ts_clock_set_tod_sync(bool on)
{
    if (s_ctod == on) {
        return;
    }
    if (s_content == CONTENT_CLOCK) {
        if (on && s_time_valid) {
            s_vtod = s_tod;
            s_vtod_saved = true;
        } else if (!on && s_vtod_saved) {
            s_tod = s_vtod;
            s_vtod_saved = false;
        }
    }
    s_ctod = on;
    s_clk_need_bake = true;
    cfg_save();
    ESP_LOGI(TAG, "clock tod sync: %s", on ? "on (background follows real time)" : "off (virtual day)");
}

bool ts_clock_tod_sync(void)
{
    return s_ctod;
}

bool ts_clock_idle(void)
{
    return s_content == CONTENT_CLOCK && !s_hud_on && !s_tf_down && !s_tf_rip && !s_full;
}

/* ---------- M3：NVS 设置持久化 ---------- */
static void cfg_save(void)
{
    if (!s_cfg_ready) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(CFG_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open rw failed (settings not saved)");
        return;
    }
    nvs_set_i32(h, "theme", s_theme_idx);
    nvs_set_i32(h, "tod", (int32_t)lroundf(s_tod * 100000.0f));
    nvs_set_i32(h, "day", (int32_t)lroundf(s_day_sec));
    nvs_set_i32(h, "rot", (int32_t)lroundf(s_rot_sec));
    nvs_set_u8(h, "rot_en", s_rot_en ? 1 : 0);
    nvs_set_i32(h, "cont", s_content);
    nvs_set_i32(h, "cstyle", s_cstyle);
    nvs_set_u8(h, "ctod", s_ctod ? 1 : 0);
    if (s_time_valid) {
        nvs_set_i64(h, "epoch", (int64_t)time(NULL));
    }
    esp_err_t e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "nvs commit failed: %s", esp_err_to_name(e));
    }
}

/* 开机读取 NVS；缺省/非法字段保持默认值，返回命中键数 */
static int cfg_load(void)
{
    nvs_handle_t h;
    if (nvs_open(CFG_NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "nvs cfg: none (defaults)");
        return 0;
    }
    int found = 0;
    int32_t v = 0;
    uint8_t u8 = 0;
    if (nvs_get_i32(h, "theme", &v) == ESP_OK && v >= 0 && v < N_THEMES) {
        s_theme_idx = (int)v;
        found++;
    }
    if (nvs_get_i32(h, "tod", &v) == ESP_OK && v >= 0 && v < 100000) {
        s_tod = (float)v / 100000.0f;
        found++;
    }
    if (nvs_get_i32(h, "day", &v) == ESP_OK && v >= 10 && v <= 86400) {
        s_day_sec = (float)v;
        found++;
    }
    if (nvs_get_i32(h, "rot", &v) == ESP_OK && v >= 5 && v <= 86400) {
        s_rot_sec = (float)v;
        found++;
    }
    if (nvs_get_u8(h, "rot_en", &u8) == ESP_OK) {
        s_rot_en = (u8 != 0);
        found++;
    }
    if (nvs_get_i32(h, "cont", &v) == ESP_OK && v >= 0 && v < N_CONTENTS) {
        s_content = (int)v;
        found++;
    }
    if (nvs_get_i32(h, "cstyle", &v) == ESP_OK && v >= 0 && v < CLK_STYLE_COUNT) {
        s_cstyle = (int)v;
        found++;
    }
    if (nvs_get_u8(h, "ctod", &u8) == ESP_OK) {
        s_ctod = (u8 != 0);
        found++;
    }
    int64_t ep = 0;
    if (nvs_get_i64(h, "epoch", &ep) == ESP_OK && epoch_ok(ep)) {
        struct timeval tv;
        tv.tv_sec = (time_t)ep;
        tv.tv_usec = 0;
        settimeofday(&tv, NULL);
        s_time_valid = true;
        found++;
        clk_tm_t tm;
        if (clk_local(&tm)) {
            ESP_LOGI(TAG, "time restored from nvs (may be stale): %04d-%02d-%02d %02d:%02d:%02d CST+8",
                     tm.year, tm.mon, tm.mday, tm.hh, tm.mm, tm.ss);
        }
    }
    nvs_close(h);
    ESP_LOGI(TAG, "nvs cfg: %d key(s) loaded (theme=%d tod=%.3f day=%.0fs rotate=%.0fs/%s content=%d:%s style=%d "
                  "ctod=%s time=%s)",
             found, s_theme_idx, s_tod, s_day_sec, s_rot_sec, s_rot_en ? "on" : "off", s_content,
             ts_content_id(s_content), s_cstyle, s_ctod ? "on" : "off", s_time_valid ? "valid" : "unset");
    return found;
}

esp_err_t ts_cfg_reset(void)
{
    nvs_handle_t h;
    if (nvs_open(CFG_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    s_tod = DEFAULT_TOD;
    s_day_sec = DEFAULT_DAY_SEC;
    s_rot_sec = DEFAULT_ROTATE_SEC;
    s_rot_en = true;
    s_paused = false;
    s_rot_t0 = esp_timer_get_time();
    s_theme_pending = 0;
    s_hud_on = false;
    s_content = 0;
    s_cstyle = 0;
    s_ctod = true;
    s_content_pending = -1;
    s_cstyle_pending = -1;
    s_time_valid = false;
    s_vtod_saved = false;
    s_clk_need_bake = true;
    s_clk_baked_style = -1;
    s_clk_baked_yday = -2;
    s_clk_last_hh = -1;
    s_tf_down = false;
    s_tf_rip = false;
    ESP_LOGI(TAG, "cfg reset to defaults: theme=0 tod=%.2f day=%.0fs rotate=%.0fs/on content=0 cstyle=0 ctod=on time=unset",
             s_tod, s_day_sec, s_rot_sec);
    return ESP_OK;
}

/* ---------- M3：食物 / 惊鱼 / 暂停 ---------- */
static float food_floor(float x)
{
    float f = (s_theme && s_theme->bubble_floor) ? s_theme->bubble_floor(x) : 294.0f;
    if (f > ts_fish_ymax) {
        f = ts_fish_ymax; /* 落点留在鱼可达范围内 */
    }
    return f;
}

int ts_feed(float x, float y, int n)
{
    if (!s_ready) {
        return 0;
    }
    if (n <= 0) {
        n = 4;
    }
    if (n > MAX_FOOD) {
        n = MAX_FOOD;
    }
    if (x < ts_fish_xmin + 6.0f) {
        x = ts_fish_xmin + 6.0f;
    }
    if (x > ts_fish_xmax - 6.0f) {
        x = ts_fish_xmax - 6.0f;
    }
    if (y < ts_fish_ymin + 6.0f) {
        y = ts_fish_ymin + 6.0f;
    }
    if (y > ts_fish_ymax - 6.0f) {
        y = ts_fish_ymax - 6.0f;
    }
    if (!ts_zone_ok(x, y, 6.0f)) {
        /* 投喂点落在水域多边形之外（山石/珊瑚/画外）时拉回画面中心方向 */
        float ccx = (ts_fish_xmin + ts_fish_xmax) * 0.5f;
        float ccy = (ts_fish_ymin + ts_fish_ymax) * 0.5f;
        for (int k = 0; k < 6 && !ts_zone_ok(x, y, 6.0f); k++) {
            x += (ccx - x) * 0.35f;
            y += (ccy - y) * 0.35f;
        }
    }
    int made = 0;
    for (int k = 0; k < n; k++) {
        int slot = -1;
        for (int i = 0; i < MAX_FOOD; i++) {
            if (!s_food[i].alive) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            break;
        }
        food_t *f = &s_food[slot];
        float px = x + (ts_frand() * 2.0f - 1.0f) * 15.0f;
        float py = y + (ts_frand() * 2.0f - 1.0f) * 11.0f;
        if (px < ts_fish_xmin + 4.0f) {
            px = ts_fish_xmin + 4.0f;
        }
        if (px > ts_fish_xmax - 4.0f) {
            px = ts_fish_xmax - 4.0f;
        }
        if (py < ts_fish_ymin + 4.0f) {
            py = ts_fish_ymin + 4.0f;
        }
        if (py > ts_fish_ymax - 4.0f) {
            py = ts_fish_ymax - 4.0f;
        }
        if (!ts_zone_ok(px, py, 3.0f)) {
            px = x;
            py = y;
            if (!ts_zone_ok(px, py, 3.0f)) {
                px = (ts_fish_xmin + ts_fish_xmax) * 0.5f;
                py = (ts_fish_ymin + ts_fish_ymax) * 0.5f;
            }
        }
        f->alive = true;
        f->bx = px;
        f->x = px;
        f->y = py;
        f->vy = 11.0f + ts_frand() * 9.0f;
        f->phase = ts_frand() * 2.0f * TS_PI;
        f->age = 0.0f;
        made++;
    }
    return made;
}

int ts_feed_auto(int n)
{
    float cx = 180.0f;
    float cy = 160.0f;
    if (!ts_zone_sample(16.0f, &cx, &cy)) {
        cx = (ts_fish_xmin + ts_fish_xmax) * 0.5f;
        cy = ts_fish_ymin + (ts_fish_ymax - ts_fish_ymin) * 0.28f;
    }
    return ts_feed(cx, cy, n);
}

void ts_scare(float x, float y)
{
    if (!s_ready) {
        return;
    }
    s_scare_x = x;
    s_scare_y = y;
    s_scare_t = SCARE_SEC;
}

void ts_touch_press(float x, float y)
{
    if (!s_ready) {
        return;
    }
    if (!s_tf_down) {
        s_tf_hold = 0.0f;
        s_tf_down = true;
    }
    s_tf_x = x;
    s_tf_y = y;
}

void ts_touch_release(float x, float y, int kind)
{
    if (!s_ready) {
        return;
    }
    s_tf_down = false;
    s_tf_hold = 0.0f;
    if (kind < 0 || kind > 4) {
        s_tf_rip = false; /* 仅取消触点，不产生水波 */
        return;
    }
    s_tf_rip = true;
    s_tf_rx = x;
    s_tf_ry = y;
    s_tf_rt = 0.0f;
    s_tf_kind = kind;
}

void ts_set_paused(bool paused)
{
    s_paused = paused;
}

void ts_set_render(bool on)
{
    if (s_render_on == on) {
        return;
    }
    s_render_on = on;
    if (on) {
        s_full = true; /* 恢复后整帧重建并全推 */
    }
}

bool ts_is_paused(void)
{
    return s_paused;
}

bool ts_food_seek(float fx, float fy, float *ox, float *oy)
{
    int bi = -1;
    float best = 240.0f * 240.0f;
    for (int i = 0; i < MAX_FOOD; i++) {
        const food_t *f = &s_food[i];
        if (!f->alive) {
            continue;
        }
        float dx = f->x - fx;
        float dy = f->y - fy;
        float d2 = dx * dx + dy * dy;
        if (d2 < best) {
            best = d2;
            bi = i;
        }
    }
    if (bi < 0) {
        return false;
    }
    if (ox) {
        *ox = s_food[bi].x;
    }
    if (oy) {
        *oy = s_food[bi].y;
    }
    return true;
}

bool ts_food_eat(float fx, float fy, float r)
{
    int bi = -1;
    float best = r * r;
    for (int i = 0; i < MAX_FOOD; i++) {
        const food_t *f = &s_food[i];
        if (!f->alive || f->age < 0.45f) {
            continue; /* 刚落下的颗粒先下沉一会儿再被吃 */
        }
        float dx = f->x - fx;
        float dy = f->y - fy;
        float d2 = dx * dx + dy * dy;
        if (d2 <= best) {
            best = d2;
            bi = i;
        }
    }
    if (bi < 0) {
        return false;
    }
    s_food[bi].alive = false;
    s_food_eaten++;
    return true;
}

bool ts_scare_get(float *sx, float *sy)
{
    if (s_scare_t <= 0.0f) {
        return false;
    }
    if (sx) {
        *sx = s_scare_x;
    }
    if (sy) {
        *sy = s_scare_y;
    }
    return true;
}

static void food_step(float dt)
{
    for (int i = 0; i < MAX_FOOD; i++) {
        food_t *f = &s_food[i];
        if (!f->alive) {
            continue;
        }
        f->age += dt;
        if (f->age >= FOOD_LIFE_SEC) {
            f->alive = false;
            continue;
        }
        f->x = f->bx + 2.5f * ts_wsinf(ts_t * 2.3f + f->phase);
        if (f->vy > 0.0f) {
            f->y += f->vy * dt;
            float rest = food_floor(f->x) - 1.0f;
            if (f->y >= rest) {
                f->y = rest;
                f->vy = 0.0f;
            }
        }
    }
}

static void draw_food(int b256)
{
    uint16_t c_core = ts_dim565(TS_RGB(236, 142, 52), b256);
    uint16_t c_hi = ts_dim565(TS_RGB(255, 224, 156), b256);
    uint16_t c_dark = ts_dim565(TS_RGB(132, 78, 30), b256);
    for (int i = 0; i < MAX_FOOD; i++) {
        const food_t *f = &s_food[i];
        if (!f->alive) {
            continue;
        }
        int cx = (int)lroundf(f->x);
        int cy = (int)lroundf(f->y);
        /* 3x3 颗粒：上排高光、下排暗边 */
        ts_put_px(cx - 1, cy - 1, c_core);
        ts_put_px(cx, cy - 1, c_hi);
        ts_put_px(cx + 1, cy - 1, c_core);
        ts_put_px(cx - 1, cy, c_core);
        ts_put_px(cx, cy, c_hi);
        ts_put_px(cx + 1, cy, c_core);
        ts_put_px(cx - 1, cy + 1, c_dark);
        ts_put_px(cx, cy + 1, c_dark);
        ts_put_px(cx + 1, cy + 1, c_dark);
        ts_add_rect(cx - 2, cy - 2, 5, 5);
    }
}

/* ---------- 鱼（通用，数量和种类由主题给） ---------- */
static fish_t s_fish[THEME_MAX_FISH];
static int s_nfish;

/* ---------- 主题切换 ---------- */
static void apply_theme(int idx)
{
    for (int i = 0; i < s_nfish; i++) {
        fish_free(&s_fish[i]);
    }
    s_nfish = 0;
    s_theme_idx = idx;
    s_theme = k_themes[idx];
    /* 慢层状态复位：主题切换后整屏重建，前景/波光重新起算 */
    s_fg_last.n = 0;
    s_rip_last.n = 0;
    s_fg_pushed.n = 0;
    s_rip_pushed.n = 0;
    s_fg_have = false;
    s_rip_have = false;
    s_fg_acc = 0.0f;
    s_rip_acc = 0.0f;
    if (s_theme->init) {
        s_theme->init();
    }
    s_zone = s_theme->fish_zone;
    s_zone_n = s_theme->fish_zone_n;
    if (s_theme->fish_xmax > s_theme->fish_xmin && s_theme->fish_ymax > s_theme->fish_ymin) {
        ts_fish_xmin = s_theme->fish_xmin;
        ts_fish_xmax = s_theme->fish_xmax;
        ts_fish_ymin = s_theme->fish_ymin;
        ts_fish_ymax = s_theme->fish_ymax;
    } else {
        ts_fish_xmin = 46.0f;
        ts_fish_xmax = 314.0f;
        ts_fish_ymin = 44.0f;
        ts_fish_ymax = 268.0f;
    }
    ts_fog = s_theme->fog ? s_theme->fog : TS_RGB(120, 160, 190);
    caus_init();
    motes_init();
    int nf = s_theme->n_fish;
    if (nf > THEME_MAX_FISH) {
        nf = THEME_MAX_FISH;
    }
    s_nfish = nf;
    ts_roster = s_fish;
    ts_roster_n = nf;
    for (int i = 0; i < nf; i++) {
        fish_init(&s_fish[i], &s_theme->fish[i], i);
    }
    int nb = s_theme->n_bubbles;
    if (nb < 0) {
        nb = 0;
    }
    if (nb > THEME_MAX_BUB) {
        nb = THEME_MAX_BUB;
    }
    s_nbub = nb;
    for (int i = 0; i < s_nbub; i++) {
        bubble_reset(&s_bub[i], true);
    }
    s_blevel = -1; /* 强制重建静态层 */
    s_full = true;
    s_nprev = 0;
    s_ncur = 0;
    s_rot_t0 = esp_timer_get_time();
    /* 切主题清掉残留食物与惊鱼状态（暂停保持） */
    for (int i = 0; i < MAX_FOOD; i++) {
        s_food[i].alive = false;
    }
    s_scare_t = 0.0f;
    s_tf_down = false;
    s_tf_rip = false;
    s_tf_hold = 0.0f;
    s_tf_rt = 0.0f;
    cfg_save();
    if (s_cfg_ready) {
        char hb[48];
        snprintf(hb, sizeof(hb), "背景 %d/%d %s", idx + 1, N_THEMES, s_theme->name);
        ts_hud_show(hb);
    }
    ESP_LOGI(TAG, "theme [%d] %s (%s): %d fish, %d bubbles, %d plants, bg=%s", idx,
             s_theme->id, s_theme->name, s_nfish, s_nbub, s_theme->n_plants,
             s_theme->bg_asset ? s_theme->bg_asset : "procedural");
}

/* ---------- 初始化 / 公开 API ---------- */
esp_err_t ts_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }
    ts_fb = tr_framebuffer();
    if (!ts_fb) {
        ESP_LOGE(TAG, "framebuffer not ready");
        return ESP_ERR_INVALID_STATE;
    }
    ts_bg = (uint16_t *)heap_caps_malloc((size_t)TS_W * TS_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ts_bg) {
        ESP_LOGE(TAG, "alloc static layer failed");
        return ESP_ERR_NO_MEM;
    }
    memset(ts_bg, 0, (size_t)TS_W * TS_H * 2);
    s_clk_base = (uint16_t *)heap_caps_malloc((size_t)TS_W * TS_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_clk_base) {
        ESP_LOGW(TAG, "clock base cache alloc failed: will rebuild dimmed bg on every bake");
    }
    s_clk_base_theme = -1;
    s_clk_base_lvl = -1;
    fx_init();
    ts_rng = (uint32_t)esp_timer_get_time() ^ 0x9E3779B9u;
    if (ts_rng == 0) {
        ts_rng = 0x1234567u;
    }
    ts_t = 0.0f;
    memset(s_food, 0, sizeof(s_food));
    s_food_eaten = 0;
    s_scare_t = 0.0f;
    s_tf_down = false;
    s_tf_rip = false;
    s_tf_hold = 0.0f;
    s_tf_rt = 0.0f;
    s_hud_on = false;
    s_paused = false;
    cfg_load(); /* 读取上次主题/昼夜/日长/轮换/内容/表盘/时间（无则默认） */
    s_ready = true;
    apply_theme(s_theme_idx);
    s_cfg_ready = true;
    if (s_content == CONTENT_CLOCK && !s_time_valid) {
        ESP_LOGW(TAG, "clock: time not set (use 'time set ...' or tools/time_sync.py)");
        ts_hud_show("时间未设置");
    }
    ESP_LOGI(TAG, "scene ready: theme=%s (%s), day=%.0fs tod=%.2f, rotate=%.0fs/%s, content=%s, style=%s, time=%s",
             s_theme->id, s_theme->name, s_day_sec, s_tod, s_rot_sec, s_rot_en ? "on" : "off",
             ts_content_id(s_content), clk_style_id(s_cstyle), s_time_valid ? "valid" : "unset");
    return ESP_OK;
}

bool ts_is_ready(void)
{
    return s_ready;
}

void ts_request_full_redraw(void)
{
    s_full = true;
    s_nprev = 0;
}

void ts_set_tod(float tod)
{
    while (tod < 0.0f) {
        tod += 1.0f;
    }
    while (tod >= 1.0f) {
        tod -= 1.0f;
    }
    s_tod = tod;
    cfg_save();
}

void ts_set_day_seconds(float sec)
{
    if (sec < 10.0f) {
        sec = 10.0f;
    }
    if (sec > 86400.0f) {
        sec = 86400.0f;
    }
    s_day_sec = sec;
    cfg_save();
}

/* ---------- 主题公开接口 ---------- */
int ts_theme_count(void)
{
    return N_THEMES;
}

const char *ts_theme_id(int idx)
{
    return (idx >= 0 && idx < N_THEMES) ? k_themes[idx]->id : "?";
}

const char *ts_theme_name(int idx)
{
    return (idx >= 0 && idx < N_THEMES) ? k_themes[idx]->name : "?";
}

const char *ts_theme_bg(int idx)
{
    if (idx < 0 || idx >= N_THEMES) {
        return "?";
    }
    return k_themes[idx]->bg_asset ? k_themes[idx]->bg_asset : "procedural";
}

int ts_theme_find(const char *id)
{
    if (!id) {
        return -1;
    }
    for (int i = 0; i < N_THEMES; i++) {
        if (strcmp(k_themes[i]->id, id) == 0) {
            return i;
        }
    }
    return -1;
}

esp_err_t ts_set_theme(int idx)
{
    if (idx < 0 || idx >= N_THEMES) {
        return ESP_ERR_INVALID_ARG;
    }
    s_theme_pending = idx;
    return ESP_OK;
}

esp_err_t ts_set_theme_by_id(const char *id)
{
    int idx = ts_theme_find(id);
    if (idx < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    return ts_set_theme(idx);
}

void ts_theme_next(void)
{
    s_theme_pending = (s_theme_idx + 1) % N_THEMES;
}

void ts_bg_step(int dir)
{
    int cur = s_theme_idx;
    if (cur < 0 || cur >= N_THEMES) {
        cur = 0;
    }
    int next = cur + (dir >= 0 ? 1 : -1);
    if (next < 0) {
        next += N_THEMES;
    }
    if (next >= N_THEMES) {
        next -= N_THEMES;
    }
    s_theme_pending = next;
}

void ts_set_rotation(float sec, bool enable)
{
    if (sec > 0.0f) {
        if (sec < 5.0f) {
            sec = 5.0f;
        }
        if (sec > 86400.0f) {
            sec = 86400.0f;
        }
        s_rot_sec = sec;
    }
    s_rot_en = enable;
    s_rot_t0 = esp_timer_get_time();
    cfg_save();
}

void ts_get_stats(ts_stats_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->fps = s_fps;
    out->tod = s_tod;
    out->day_sec = s_day_sec;
    out->level = (s_blevel < 0) ? 0 : s_blevel;
    out->fish = s_nfish;
    out->bubbles = s_nbub;
    out->weeds = s_theme ? s_theme->n_plants : 0;
    out->step_ms = s_step_ms;
    out->p_restore = s_phase_ms[PH_RESTORE];
    out->p_weeds = s_phase_ms[PH_WEEDS];
    out->p_bubbles = s_phase_ms[PH_BUBBLES];
    out->p_fish = s_phase_ms[PH_FISH];
    out->p_bg = s_phase_ms[PH_BG];
    out->p_ripple = s_phase_ms[PH_RIPPLE];
    out->p_fg = s_phase_ms[PH_FG];
    out->bg_builds = s_bg_builds;
    out->theme_idx = s_theme_idx;
    strncpy(out->theme, s_theme ? s_theme->id : "?", sizeof(out->theme) - 1);
    out->rotate_sec = s_rot_sec;
    out->rotate_enabled = s_rot_en ? 1 : 0;
    int nf = 0;
    for (int i = 0; i < MAX_FOOD; i++) {
        if (s_food[i].alive) {
            nf++;
        }
    }
    out->food = nf;
    out->eaten = s_food_eaten;
    out->paused = s_paused ? 1 : 0;
    out->content_idx = s_content;
    strncpy(out->content, ts_content_id(s_content), sizeof(out->content) - 1);
    out->clock_style_idx = s_cstyle;
    strncpy(out->clock_style, ts_clock_style_id(s_cstyle), sizeof(out->clock_style) - 1);
    out->clk_hh = s_clk_hh;
    out->clk_mm = s_clk_mm;
    out->clk_ss = s_clk_ss;
    out->time_valid = s_time_valid ? 1 : 0;
    out->ctod = s_ctod ? 1 : 0;
    out->clk_bakes = s_clk_bakes;
}

/* ---------- M3.14 内容 / 表盘切换与时钟页渲染 ---------- */
static void apply_content(int idx)
{
    if (idx < 0 || idx >= N_CONTENTS) {
        idx = 0;
    }
    bool was_clock = (s_content == CONTENT_CLOCK);
    bool now_clock = (idx == CONTENT_CLOCK);
    if (now_clock && !was_clock && s_ctod && !s_vtod_saved) {
        s_vtod = s_tod;
        s_vtod_saved = true;
    }
    if (!now_clock && was_clock && s_vtod_saved) {
        s_tod = s_vtod;
        s_vtod_saved = false;
    }
    s_content = idx;
    s_blevel = -1;
    s_full = true;
    s_nprev = 0;
    s_ncur = 0;
    s_tf_down = false;
    s_tf_hold = 0.0f;
    s_clk_need_bake = true;
    s_clk_baked_style = -1;
    s_clk_baked_yday = -2;
    s_clk_last_hh = -1;
    s_clk_last_mm = -1;
    s_clk_last_ss = -1;
    s_rot_t0 = esp_timer_get_time();
    if (now_clock && !s_time_valid) {
        ESP_LOGW(TAG, "clock: time not set (use 'time set ...' or tools/time_sync.py)");
        ts_hud_show("时间未设置");
    } else {
        char hb[48];
        snprintf(hb, sizeof(hb), "内容 %d/%d %s", idx + 1, N_CONTENTS, k_contents[idx].name);
        ts_hud_show(hb);
    }
    cfg_save();
    ESP_LOGI(TAG, "content [%d] %s (%s)%s", idx, k_contents[idx].id, k_contents[idx].name,
             now_clock ? (s_time_valid ? "" : " [time unset]") : "");
}

static void apply_style(int idx)
{
    if (idx < 0 || idx >= CLK_STYLE_COUNT) {
        idx = 0;
    }
    s_cstyle = idx;
    s_clk_need_bake = true;
    s_clk_baked_style = -1;
    cfg_save();
    if (s_content == CONTENT_CLOCK) {
        char hb[48];
        snprintf(hb, sizeof(hb), "表盘 %d/%d %s", idx + 1, CLK_STYLE_COUNT, clk_style_name(idx));
        ts_hud_show(hb);
    }
    ESP_LOGI(TAG, "clock style [%d] %s (%s)", idx, clk_style_id(idx), clk_style_name(idx));
}

/* 帧率/阶段耗时统计（1 秒窗口）——水族馆与时钟页共用 */
static void scene_stats_tick(int64_t step_t0)
{
    float step_ms = (float)(esp_timer_get_time() - step_t0) / 1000.0f;
    s_step_ms += (step_ms - s_step_ms) * 0.05f;
    int64_t now = esp_timer_get_time();
    if (s_fps_t0 == 0) {
        s_fps_t0 = now;
    }
    s_frames++;
    int64_t el = now - s_fps_t0;
    if (el >= 1000000) {
        s_fps = (float)s_frames * 1000000.0f / (float)el;
        for (int i = 0; i < PH_N; i++) {
            s_phase_ms[i] = (s_frames > 0) ? (float)s_acc_t[i] / 1000.0f / (float)s_frames : 0.0f;
            s_acc_t[i] = 0;
        }
        s_bg_builds = 0;
        s_clk_bakes = 0;
        s_frames = 0;
        s_fps_t0 = now;
    }
}

static void clock_dim_bg(int b256)
{
    size_t n = (size_t)TS_W * TS_H;
    for (size_t i = 0; i < n; i++) {
        ts_bg[i] = ts_dim565(ts_bg[i], b256);
    }
}

static void clock_maybe_persist(void)
{
    if (!s_time_valid) {
        return;
    }
    int64_t now_ms = esp_timer_get_time() / 1000;
    if (now_ms - s_epoch_save_ms >= EPOCH_SAVE_MS) {
        s_epoch_save_ms = now_ms;
        time_persist_epoch();
    }
}

/* 时钟页：事件驱动（秒变/烘焙/HUD/触摸反馈才渲染），复用 ts_bg 静态层 + 指针逐帧还原 */
static void clock_step(float dt, int64_t step_t0)
{
    clk_tm_t tm;
    bool have = clk_local(&tm);
    if (have && s_ctod) {
        if (!s_vtod_saved) {
            s_vtod = s_tod;
            s_vtod_saved = true;
        }
        s_tod = (float)(tm.hh * 3600 + tm.mm * 60 + tm.ss) / 86400.0f;
    } else if (have) {
        s_tod += dt / s_day_sec;
        if (s_tod >= 1.0f) {
            s_tod -= floorf(s_tod);
        }
    } else {
        /* 未校时：展示位固定 10:10，背景亮度也固定在 10:10 对应档位，避免虚拟时钟漂移导致周期性重烘 */
        s_tod = (10.0f * 3600.0f + 10.0f * 60.0f) / 86400.0f;
    }
    int hh = have ? tm.hh : 10;
    int mm = have ? tm.mm : 10;
    int ss = have ? tm.ss : 0;
    s_clk_hh = hh;
    s_clk_mm = mm;
    s_clk_ss = ss;
    int yday = have ? tm.yday : -1;
    int lvl = (int)(b_of_tod(s_tod) * 31.0f + 0.5f);
    if (lvl < 0) {
        lvl = 0;
    }
    if (lvl > 31) {
        lvl = 31;
    }

    bool need_bake = (lvl != s_blevel) || s_clk_need_bake || (yday != s_clk_baked_yday) ||
                     (s_cstyle != s_clk_baked_style);
    if (need_bake) {
        int64_t t0 = esp_timer_get_time();
        bool base_hit = (s_clk_base && s_clk_base_theme == s_theme_idx && s_clk_base_lvl == lvl);
        if (base_hit) {
            memcpy(ts_bg, s_clk_base, (size_t)TS_W * TS_H * 2);
        } else {
            s_theme->build_bg(lvl);
            bg_finish(lvl);
            clock_dim_bg(CLK_DIM256);
            if (s_clk_base) {
                memcpy(s_clk_base, ts_bg, (size_t)TS_W * TS_H * 2);
                s_clk_base_theme = s_theme_idx;
                s_clk_base_lvl = lvl;
            }
        }
        int64_t tb = esp_timer_get_time();
        clk_face_bake(s_cstyle, have ? tm.year : 0, have ? tm.mon : 0, have ? tm.mday : 0, have);
        int64_t t1 = esp_timer_get_time();
        s_blevel = lvl;
        s_clk_baked_style = s_cstyle;
        s_clk_baked_yday = yday;
        s_clk_need_bake = false;
        s_full = true;
        s_bg_builds++;
        s_clk_bakes++;
        s_acc_t[PH_BG] += t1 - t0;
        ESP_LOGI(TAG, "clock bake: style=%d:%s lvl=%d total=%ld ms (base=%ld%s face=%ld)", s_cstyle,
                 clk_style_id(s_cstyle), lvl, (long)((t1 - t0) / 1000), (long)((tb - t0) / 1000),
                 base_hit ? " hit" : " rebuild", (long)((t1 - tb) / 1000));
    }

    bool tchg = (hh != s_clk_last_hh || mm != s_clk_last_mm || ss != s_clk_last_ss);
    bool need = s_full || tchg || s_hud_on || s_tf_down || s_tf_rip;
    if (!need) {
        clock_maybe_persist();
        return;
    }
    if (s_full) {
        memcpy(ts_fb, ts_bg, (size_t)TS_W * TS_H * 2);
        tr_invalidate();
        s_full = false;
        s_nprev = 0;
    } else {
        for (int i = 0; i < s_nprev; i++) {
            restore_rect(&s_prev[i]);
        }
    }
    s_ncur = 0;
    s_overflow = false;
    clk_face_draw(s_cstyle, hh, mm, ss, have);
    draw_touch_fx(dt);
    hud_draw(dt);
    if (s_overflow) {
        s_full = true;
    }
    int n = s_ncur;
    memcpy(s_prev, s_cur, (size_t)n * sizeof(rect_t));
    s_nprev = n;
    s_ncur = 0;
    s_clk_last_hh = hh;
    s_clk_last_mm = mm;
    s_clk_last_ss = ss;
    scene_stats_tick(step_t0);
    clock_maybe_persist();
}

void ts_step(float dt)
{
    if (!s_ready || !s_render_on) {
        return;
    }
    if (dt < 0.0f) {
        dt = 0.0f;
    }
    if (dt > 0.1f) {
        dt = 0.1f;
    }
    int64_t step_t0 = esp_timer_get_time();

    /* 主题切换（控制台/轮询请求） */
    int pend = s_theme_pending;
    if (pend >= 0) {
        s_theme_pending = -1;
        if (pend != s_theme_idx) {
            apply_theme(pend);
        } else {
            s_rot_t0 = esp_timer_get_time();
            cfg_save(); /* ts_cfg_reset 等把主题指回当前主题时也要落盘 */
        }
    }
    /* 内容 / 表盘切换（上/下滑、长按、控制台请求） */
    int cpend = s_content_pending;
    if (cpend >= 0) {
        s_content_pending = -1;
        if (cpend != s_content) {
            apply_content(cpend);
        }
    }
    int spend = s_cstyle_pending;
    if (spend >= 0) {
        s_cstyle_pending = -1;
        if (spend != s_cstyle) {
            apply_style(spend);
        }
    }
    /* 定时轮换（现实时间，暂停不影响切换） */
    if (s_rot_en && s_rot_sec > 0.0f) {
        int64_t now_us = esp_timer_get_time();
        if ((float)(now_us - s_rot_t0) >= s_rot_sec * 1000000.0f) {
            apply_theme((s_theme_idx + 1) % N_THEMES);
        }
    }

    /* 时钟内容：事件驱动静态表盘路径（水族馆路径完全不变） */
    if (s_content == CONTENT_CLOCK) {
        clock_step(dt, step_t0);
        return;
    }

    float sim_dt = s_paused ? 0.0f : dt;
    ts_t += sim_dt;
    /* 虚拟相机缓慢漂移：鱼/气泡/光斑/微粒按深度产生视差，整个水体有体积感 */
    ts_cam_x = 4.6f * ts_wsinf(ts_t * 0.31f) + 1.6f * ts_wsinf(ts_t * 0.73f + 1.3f);
    ts_cam_y = 3.2f * ts_wsinf(ts_t * 0.24f + 0.6f);
    /* 近景视差：比最近处鱼（par≈1.6）更大，前景相对鱼群反向错动 */
    s_fg_dx = ts_cam_x * 1.6f;
    s_fg_dy = ts_cam_y * 1.1f;
    s_tod += sim_dt / s_day_sec;
    if (s_tod >= 1.0f) {
        s_tod -= floorf(s_tod);
    }
    if (s_scare_t > 0.0f && sim_dt > 0.0f) {
        s_scare_t -= sim_dt;
        if (s_scare_t < 0.0f) {
            s_scare_t = 0.0f;
        }
    }

    /* 昼夜亮度量化到 32 档：档位变了才重建静态层（偶发全屏刷新） */
    int lvl = (int)(b_of_tod(s_tod) * 31.0f + 0.5f);
    int64_t t_bg0 = esp_timer_get_time();
    if (lvl != s_blevel) {
        s_blevel = lvl;
        s_theme->build_bg(lvl);
        bg_finish(lvl);
        s_bg_builds++;
        s_full = true;
    }
    int64_t t_bg1 = esp_timer_get_time();
    s_acc_t[PH_BG] += t_bg1 - t_bg0;

    if (s_full) {
        memcpy(ts_fb, ts_bg, (size_t)TS_W * TS_H * 2);
        tr_invalidate();
        s_full = false;
        s_nprev = 0;
    } else {
        for (int i = 0; i < s_nprev; i++) {
            restore_rect(&s_prev[i]);
        }
    }
    /* 慢层（前景/波光）上帧画过的范围静默还原到静态层，再让鱼/气泡/前景按序重画 */
    slow_restore(&s_fg_last);
    slow_restore(&s_rip_last);
    s_ncur = 0;
    s_overflow = false;
    int64_t t_rs1 = esp_timer_get_time();
    s_acc_t[PH_RESTORE] += t_rs1 - t_bg1;

    int b256 = dim256();
    if (s_theme->draw_plants) {
        s_theme->draw_plants(b256);
    }
    int64_t t_wd1 = esp_timer_get_time();
    draw_caustic(b256);
    s_slow.n = 0;
    int64_t t_rp0 = esp_timer_get_time();
    draw_ripples(b256);
    if (s_theme->ripple > 0 && s_slow.n > 0) {
        s_rip_last = s_slow;
        s_rip_acc += sim_dt;
        if (!s_rip_have || s_rip_acc >= 0.13f) {
            s_rip_acc = 0.0f;
            slow_push(&s_rip_pushed, &s_rip_have, &s_slow);
        }
    } else {
        s_rip_last.n = 0;
        s_rip_acc = 0.0f;
        s_rip_have = false;
    }
    int64_t t_rp1 = esp_timer_get_time();
    s_acc_t[PH_RIPPLE] += t_rp1 - t_rp0;
    draw_bubbles(sim_dt, b256);
    draw_motes(false, sim_dt, b256);
    int64_t t_bb1 = esp_timer_get_time();
    food_step(sim_dt);
    draw_food(b256);
    /* 鱼影（软阴影，画在所有鱼之前） */
    for (int i = 0; i < s_nfish; i++) {
        fish_draw_shadow(&s_fish[i]);
    }
    /* 按深度从远（小）到近（大）依次绘制，避免远处的鱼盖住近处的鱼 */
    int order[THEME_MAX_FISH];
    for (int i = 0; i < s_nfish; i++) {
        order[i] = i;
    }
    for (int i = 1; i < s_nfish; i++) {
        int v = order[i];
        int j = i - 1;
        float dv = fish_sort_depth(&s_fish[v]);
        while (j >= 0 && fish_sort_depth(&s_fish[order[j]]) > dv) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = v;
    }
    for (int i = 0; i < s_nfish; i++) {
        fish_step_and_draw(&s_fish[order[i]], sim_dt, b256);
    }
    draw_motes(true, sim_dt, b256);
    /* 前景遮挡层：水草/珊瑚/冰棱/芦苇剪影，盖在鱼与微粒之上；慢速节流标脏 */
    int64_t t_fg0 = esp_timer_get_time();
    if (s_theme->draw_fg) {
        s_slow.n = 0;
        s_theme->draw_fg(b256);
        s_fg_last = s_slow;
        if (s_slow.n > 0) {
            s_fg_acc += sim_dt;
            if (!s_fg_have || s_fg_acc >= 0.26f) {
                s_fg_acc = 0.0f;
                slow_push(&s_fg_pushed, &s_fg_have, &s_slow);
            }
        }
    } else {
        s_fg_last.n = 0;
        s_fg_acc = 0.0f;
        s_fg_have = false;
    }
    int64_t t_fs1 = esp_timer_get_time();
    /* 触摸反馈叠在最上层（触点光环 / 抬指水波）；无交互时零开销 */
    draw_touch_fx(dt);
    hud_draw(dt);
    s_acc_t[PH_WEEDS] += t_wd1 - t_rs1;
    s_acc_t[PH_BUBBLES] += t_bb1 - t_wd1;
    s_acc_t[PH_FISH] += t_fg0 - t_bb1;
    s_acc_t[PH_FG] += t_fs1 - t_fg0;

    if (s_overflow) {
        s_full = true; /* 动态矩形过多：下帧整屏重建，保证正确 */
    }

    int n = s_ncur;
    memcpy(s_prev, s_cur, (size_t)n * sizeof(rect_t));
    s_nprev = n;
    s_ncur = 0;

    /* 帧率与分阶段耗时统计（1 秒窗口） */
    scene_stats_tick(step_t0);
}
