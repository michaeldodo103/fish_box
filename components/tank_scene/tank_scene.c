#include "tank_scene.h"

#include <math.h>
#include <string.h>

#include "bsp_lcd.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fish.h"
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
#define PH_N       5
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
static bool s_paused;
static bool s_cfg_ready; /* ts_init 完成前不写 NVS */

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
        int rx = c->rx, ry = c->ry;
        float cx = c->bx + c->ax * ts_wsinf(c->w1 * ts_t + c->ph) + ts_cam_x * 0.5f;
        float cy = c->by + c->ay * ts_wsinf(c->w2 * ts_t + c->ph * 1.7f) + ts_cam_y * 0.5f;
        int cxi = (int)lroundf(cx);
        int cyi = (int)lroundf(cy);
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
    nvs_close(h);
    ESP_LOGI(TAG, "nvs cfg: %d key(s) loaded (theme=%d tod=%.3f day=%.0fs rotate=%.0fs/%s)", found,
             s_theme_idx, s_tod, s_day_sec, s_rot_sec, s_rot_en ? "on" : "off");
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
    ESP_LOGI(TAG, "cfg reset to defaults: theme=0 tod=%.2f day=%.0fs rotate=%.0fs/on", s_tod,
             s_day_sec, s_rot_sec);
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
    if (x <= 2.0f) {
        x = 180.0f; /* 触摸 X 轴卡 1 时兜底 */
    }
    s_scare_x = x;
    s_scare_y = y;
    s_scare_t = SCARE_SEC;
}

void ts_set_paused(bool paused)
{
    s_paused = paused;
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
    cfg_save();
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
    fx_init();
    ts_rng = (uint32_t)esp_timer_get_time() ^ 0x9E3779B9u;
    if (ts_rng == 0) {
        ts_rng = 0x1234567u;
    }
    ts_t = 0.0f;
    memset(s_food, 0, sizeof(s_food));
    s_food_eaten = 0;
    s_scare_t = 0.0f;
    s_paused = false;
    cfg_load(); /* 读取上次主题/昼夜/日长/轮换（无则默认） */
    s_ready = true;
    apply_theme(s_theme_idx);
    s_cfg_ready = true;
    ESP_LOGI(TAG, "scene ready: theme=%s (%s), day=%.0fs tod=%.2f, rotate=%.0fs/%s",
             s_theme->id, s_theme->name, s_day_sec, s_tod, s_rot_sec, s_rot_en ? "on" : "off");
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
}

void ts_step(float dt)
{
    if (!s_ready) {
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
    /* 定时轮换（现实时间，暂停不影响切换） */
    if (s_rot_en && s_rot_sec > 0.0f) {
        int64_t now_us = esp_timer_get_time();
        if ((float)(now_us - s_rot_t0) >= s_rot_sec * 1000000.0f) {
            apply_theme((s_theme_idx + 1) % N_THEMES);
        }
    }

    float sim_dt = s_paused ? 0.0f : dt;
    ts_t += sim_dt;
    /* 虚拟相机缓慢漂移：鱼/气泡/光斑/微粒按深度产生视差，整个水体有体积感 */
    ts_cam_x = 4.6f * ts_wsinf(ts_t * 0.31f) + 1.6f * ts_wsinf(ts_t * 0.73f + 1.3f);
    ts_cam_y = 3.2f * ts_wsinf(ts_t * 0.24f + 0.6f);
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
        while (j >= 0 && s_fish[order[j]].zk > s_fish[v].zk) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = v;
    }
    for (int i = 0; i < s_nfish; i++) {
        fish_step_and_draw(&s_fish[order[i]], sim_dt, b256);
    }
    draw_motes(true, sim_dt, b256);
    int64_t t_fs1 = esp_timer_get_time();
    s_acc_t[PH_WEEDS] += t_wd1 - t_rs1;
    s_acc_t[PH_BUBBLES] += t_bb1 - t_wd1;
    s_acc_t[PH_FISH] += t_fs1 - t_bb1;

    if (s_overflow) {
        s_full = true; /* 动态矩形过多：下帧整屏重建，保证正确 */
    }

    int n = s_ncur;
    memcpy(s_prev, s_cur, (size_t)n * sizeof(rect_t));
    s_nprev = n;
    s_ncur = 0;

    /* 帧率统计（1 秒窗口） */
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
        s_frames = 0;
        s_fps_t0 = now;
    }
}
