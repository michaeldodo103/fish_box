#include "tank_render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bsp_lcd.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "tank_render";

#define W LCD_H_RES
#define H LCD_V_RES
#define R2_LIMIT (4 * LCD_RADIUS_SQ)

static uint16_t *s_fb;          /* PSRAM 整帧缓冲，小端 RGB565 */

/* 脏矩形列表：逐对象记录，flush 时按 40 行带分组 + 横向合并，只推真正变动的像素。
 * 列表溢出则退化为整屏推送（保证正确性）。 */
#define MAX_DIRTY   256
#define MERGE_GAP   2   /* 同带内横向间隔 <= 2px 的区间合并成一次传输（过大反而扩大推送面积） */
typedef struct {
    int16_t x0, y0, x1, y1; /* 闭区间 */
} dirty_rect_t;
static dirty_rect_t s_dirty[MAX_DIRTY];
static int s_ndirty;
static bool s_dirty_full;
static dirty_rect_t s_grp[MAX_DIRTY]; /* flush 组内临时（渲染单线程） */

static uint32_t s_flush_px;     /* 上次 flush 实际推送的像素数 */
static int s_flush_calls;       /* 上次 flush 的传输次数 */
static float s_flush_ms;        /* 上次 flush 耗时 */
static bsp_lcd_timing_t s_lcd_tim; /* 上次 flush 的 LCD 分段累计 */

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3));
}

static int isqrt_int(int v)
{
    if (v <= 0) {
        return 0;
    }
    int s = (int)sqrtf((float)v);
    while ((s + 1) * (s + 1) <= v) {
        s++;
    }
    while (s * s > v) {
        s--;
    }
    return s;
}

static void mark_dirty(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    int x1 = x + w - 1;
    int y1 = y + h - 1;
    x = imax(x, 0);
    y = imax(y, 0);
    x1 = imin(x1, W - 1);
    y1 = imin(y1, H - 1);
    if (x > x1 || y > y1) {
        return;
    }
    if (s_dirty_full) {
        return;
    }
    if (s_ndirty < MAX_DIRTY) {
        dirty_rect_t *r = &s_dirty[s_ndirty++];
        r->x0 = (int16_t)x;
        r->y0 = (int16_t)y;
        r->x1 = (int16_t)x1;
        r->y1 = (int16_t)y1;
    } else {
        s_dirty_full = true;
        s_ndirty = 0;
    }
}

/* 推送一个矩形块（≤ LCD_BAND_H 行）：先把圆外像素强制黑，再整块 DMA 推屏 */
static esp_err_t flush_chunk(int x0, int y0, int x1, int y1)
{
    for (int y = y0; y <= y1; y++) {
        int dy = (y << 1) - (H - 1);
        int lim = R2_LIMIT - dy * dy;
        uint16_t *row = &s_fb[(size_t)y * W];
        if (lim < 0) {
            for (int x = x0; x <= x1; x++) {
                row[x] = 0;
            }
            continue;
        }
        int s = isqrt_int(lim);
        int xmin = ((H - 1) - s + 1) / 2; /* ceil */
        int xmax = ((H - 1) + s) / 2;     /* floor */
        if (xmin < 0) {
            xmin = 0;
        }
        if (xmax > W - 1) {
            xmax = W - 1;
        }
        int lx1 = imin(x1, xmin - 1);
        for (int x = x0; x <= lx1; x++) {
            row[x] = 0;
        }
        int rx0 = imax(x0, xmax + 1);
        for (int x = rx0; x <= x1; x++) {
            row[x] = 0;
        }
    }
    int w = x1 - x0 + 1;
    int h = y1 - y0 + 1;
    esp_err_t ret = bsp_lcd_draw_bitmap(x0, y0, w, h, &s_fb[(size_t)y0 * W + x0], W);
    if (ret == ESP_OK) {
        s_flush_px += (uint32_t)w * (uint32_t)h;
        s_flush_calls++;
    }
    return ret;
}

/* 推送矩形区域：按 LCD_BAND_H 行分块，保证单次 DMA 缓冲 ≤ 360*40*2 = 28.8KB（留在内部 RAM） */
static esp_err_t flush_region(int x0, int y0, int x1, int y1)
{
    for (int y = y0; y <= y1; y += LCD_BAND_H) {
        int ye = imin(y + LCD_BAND_H - 1, y1);
        esp_err_t ret = flush_chunk(x0, y, x1, ye);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    return ESP_OK;
}

esp_err_t tr_init(void)
{
    if (s_fb) {
        return ESP_OK;
    }
    s_fb = (uint16_t *)heap_caps_malloc((size_t)W * H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fb) {
        ESP_LOGE(TAG, "alloc framebuffer %u B in PSRAM failed", (unsigned)(W * H * 2));
        return ESP_ERR_NO_MEM;
    }
    memset(s_fb, 0, (size_t)W * H * 2);
    s_ndirty = 0;
    s_dirty_full = false;
    s_flush_px = 0;
    s_flush_calls = 0;
    s_flush_ms = 0.0f;
    ESP_LOGI(TAG, "framebuffer ready: %dx%d RGB565 in PSRAM (%u B), band=%d rows",
             W, H, (unsigned)(W * H * 2), LCD_BAND_H);
    return ESP_OK;
}

bool tr_is_ready(void)
{
    return s_fb != NULL;
}

void tr_invalidate(void)
{
    s_dirty_full = true;
    s_ndirty = 0;
}

uint16_t *tr_framebuffer(void)
{
    return s_fb;
}

void tr_mark_dirty(int x, int y, int w, int h)
{
    mark_dirty(x, y, w, h);
}

void tr_fill(uint16_t color)
{
    if (!s_fb) {
        return;
    }
    for (size_t i = 0; i < (size_t)W * H; i++) {
        s_fb[i] = color;
    }
    tr_invalidate();
}

void tr_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    if (!s_fb || w <= 0 || h <= 0) {
        return;
    }
    int xa = imax(x, 0);
    int xb = imin(x + w - 1, W - 1);
    int ya = imax(y, 0);
    int yb = imin(y + h - 1, H - 1);
    if (xa > xb || ya > yb) {
        return;
    }
    for (int yy = ya; yy <= yb; yy++) {
        uint16_t *row = &s_fb[(size_t)yy * W];
        for (int xx = xa; xx <= xb; xx++) {
            row[xx] = color;
        }
    }
    mark_dirty(xa, ya, xb - xa + 1, yb - ya + 1);
}

void tr_blit(int x, int y, const uint16_t *pix, int w, int h, uint16_t key)
{
    if (!s_fb || !pix || w <= 0 || h <= 0) {
        return;
    }
    int xa = imax(x, 0);
    int xb = imin(x + w - 1, W - 1);
    int ya = imax(y, 0);
    int yb = imin(y + h - 1, H - 1);
    if (xa > xb || ya > yb) {
        return;
    }
    for (int yy = ya; yy <= yb; yy++) {
        const uint16_t *src = &pix[(size_t)(yy - y) * w];
        uint16_t *dst = &s_fb[(size_t)yy * W];
        for (int xx = xa; xx <= xb; xx++) {
            uint16_t c = src[xx - x];
            if (c != key) {
                dst[xx] = c;
            }
        }
    }
    mark_dirty(xa, ya, xb - xa + 1, yb - ya + 1);
}

esp_err_t tr_flush(void)
{
    if (!s_fb) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_dirty_full && s_ndirty == 0) {
        s_flush_px = 0;
        s_flush_calls = 0;
        s_flush_ms = 0.0f;
        return ESP_OK;
    }
    int64_t t0 = esp_timer_get_time();
    s_flush_px = 0;
    s_flush_calls = 0;
    esp_err_t ret = ESP_OK;

    if (s_dirty_full) {
        s_dirty_full = false;
        s_ndirty = 0;
        ret = flush_region(0, 0, W - 1, H - 1);
        s_flush_ms = (float)(esp_timer_get_time() - t0) / 1000.0f;
        bsp_lcd_timing_take(&s_lcd_tim);
        return ret;
    }

    for (int by = 0; by < H && ret == ESP_OK; by += LCD_BAND_H) {
        int by1 = imin(by + LCD_BAND_H - 1, H - 1);
        /* 1) 收集与本带相交的脏矩形，裁到带内，按 x0 插入排序 */
        int n = 0;
        for (int i = 0; i < s_ndirty; i++) {
            const dirty_rect_t *r = &s_dirty[i];
            if (r->y1 < by || r->y0 > by1) {
                continue;
            }
            dirty_rect_t t;
            t.x0 = r->x0;
            t.x1 = r->x1;
            t.y0 = (int16_t)imax((int)r->y0, by);
            t.y1 = (int16_t)imin((int)r->y1, by1);
            int j = n;
            while (j > 0 && s_grp[j - 1].x0 > t.x0) {
                s_grp[j] = s_grp[j - 1];
                j--;
            }
            s_grp[j] = t;
            n++;
        }
        /* 2) 横向合并重叠/相邻区间，逐段推送 */
        int i = 0;
        while (i < n && ret == ESP_OK) {
            dirty_rect_t g = s_grp[i++];
            while (i < n && s_grp[i].x0 <= g.x1 + MERGE_GAP) {
                const dirty_rect_t *q = &s_grp[i++];
                if (q->x1 > g.x1) {
                    g.x1 = q->x1;
                }
                if (q->y0 < g.y0) {
                    g.y0 = q->y0;
                }
                if (q->y1 > g.y1) {
                    g.y1 = q->y1;
                }
            }
            ret = flush_region(g.x0, g.y0, g.x1, g.y1);
        }
    }
    s_ndirty = 0;
    s_flush_ms = (float)(esp_timer_get_time() - t0) / 1000.0f;
    bsp_lcd_timing_take(&s_lcd_tim);
    return ret;
}

void tr_get_flush_stats(tr_flush_stats_t *out)
{
    if (!out) {
        return;
    }
    out->px = s_flush_px;
    out->calls = (int)s_flush_calls;
    out->ms = s_flush_ms;
    out->win_ms = s_lcd_tim.win_ms;
    out->swap_ms = s_lcd_tim.swap_ms;
    out->tx_ms = s_lcd_tim.tx_ms;
    out->wait_ms = s_lcd_tim.wait_ms;
    out->isr_ms = s_lcd_tim.isr_ms;
    out->wake_ms = s_lcd_tim.wake_ms;
}

/* ---------------- M1 验收：动态精灵帧率测试 ---------------- */

#define DEMO_BALLS 8
#define BALL_W 24
#define BALL_H 24

static uint16_t s_ball_pix[DEMO_BALLS][BALL_W * BALL_H];

static inline uint16_t bg_px(int x, int y)
{
    (void)x;
    int t = y * 255 / (H - 1);
    return rgb565((uint8_t)(40 - t * 32 / 255), (uint8_t)(140 - t * 105 / 255),
                  (uint8_t)(200 - t * 115 / 255));
}

static void bg_fill_rect(int x, int y, int w, int h)
{
    int xa = imax(x, 0);
    int xb = imin(x + w - 1, W - 1);
    int ya = imax(y, 0);
    int yb = imin(y + h - 1, H - 1);
    if (xa > xb || ya > yb) {
        return;
    }
    for (int yy = ya; yy <= yb; yy++) {
        uint16_t *row = &s_fb[(size_t)yy * W];
        for (int xx = xa; xx <= xb; xx++) {
            row[xx] = bg_px(xx, yy);
        }
    }
    mark_dirty(xa, ya, xb - xa + 1, yb - ya + 1);
}

static void make_ball(uint16_t *sp, uint16_t c)
{
    uint16_t hi = rgb565(255, 255, 255);
    for (int y = 0; y < BALL_H; y++) {
        for (int x = 0; x < BALL_W; x++) {
            int dx = 2 * x - (BALL_W - 1);
            int dy = 2 * y - (BALL_H - 1);
            int d2 = dx * dx + dy * dy;
            uint16_t v = 0;
            if (d2 <= (BALL_W - 1) * (BALL_W - 1)) {
                v = (dx <= -6 && dy <= -6) ? hi : c;
            }
            sp[y * BALL_W + x] = v;
        }
    }
}

esp_err_t tr_fps_demo(int frames, tr_fps_stats_t *out)
{
    if (!s_fb) {
        return ESP_ERR_INVALID_STATE;
    }
    if (frames < 4) {
        frames = 4;
    }

    /* 1) 背景：静态蓝色竖向渐变（整屏推一次，同时量全屏推屏耗时） */
    for (int y = 0; y < H; y++) {
        uint16_t *row = &s_fb[(size_t)y * W];
        for (int x = 0; x < W; x++) {
            row[x] = bg_px(x, y);
        }
    }
    tr_invalidate();
    int64_t t0 = esp_timer_get_time();
    esp_err_t ret = tr_flush();
    int64_t t1 = esp_timer_get_time();
    if (ret != ESP_OK) {
        return ret;
    }
    float full_ms = (float)(t1 - t0) / 1000.0f;

    /* 2) 精灵与初值 */
    static const uint16_t cols[DEMO_BALLS] = {
        0xF800, 0xFD20, 0xFFE0, 0x07E0, 0x07FF, 0x001F, 0xF81F, 0xFFFF};
    static int16_t px[DEMO_BALLS], py[DEMO_BALLS], vx[DEMO_BALLS], vy[DEMO_BALLS];
    static const int8_t vxs[DEMO_BALLS] = {3, -2, 2, -3, 3, -3, 2, -2};
    static const int8_t vys[DEMO_BALLS] = {2, 3, -3, 2, 3, -3, 2, 2};
    const int m = 8;
    for (int i = 0; i < DEMO_BALLS; i++) {
        make_ball(s_ball_pix[i], cols[i]);
        px[i] = (int16_t)(24 + i * 38);
        py[i] = (int16_t)(40 + (i & 3) * 70);
        vx[i] = vxs[i];
        vy[i] = vys[i];
    }

    float sum_ms = 0.0f, min_ms = 1e9f, max_ms = 0.0f;

    for (int f = 0; f < frames; f++) {
        int64_t f0 = esp_timer_get_time();

        for (int i = 0; i < DEMO_BALLS; i++) {
            bg_fill_rect(px[i], py[i], BALL_W, BALL_H); /* 擦除旧位置 */

            int nx = px[i] + vx[i];
            int ny = py[i] + vy[i];
            if (nx < m || nx > W - BALL_W - m) {
                vx[i] = (int16_t)-vx[i];
                nx = px[i] + vx[i];
            }
            if (ny < m || ny > H - BALL_H - m) {
                vy[i] = (int16_t)-vy[i];
                ny = py[i] + vy[i];
            }
            px[i] = (int16_t)nx;
            py[i] = (int16_t)ny;
            tr_blit(px[i], py[i], s_ball_pix[i], BALL_W, BALL_H, 0); /* 画新位置 */
        }

        ret = tr_flush();
        int64_t f1 = esp_timer_get_time();
        if (ret != ESP_OK) {
            return ret;
        }
        float ms = (float)(f1 - f0) / 1000.0f;
        sum_ms += ms;
        if (ms < min_ms) {
            min_ms = ms;
        }
        if (ms > max_ms) {
            max_ms = ms;
        }
    }

    if (out) {
        out->frames = frames;
        out->avg_ms = sum_ms / (float)frames;
        out->min_ms = min_ms;
        out->max_ms = max_ms;
        out->full_ms = full_ms;
        out->fps = (out->avg_ms > 0.0f) ? (1000.0f / out->avg_ms) : 0.0f;
    }
    return ESP_OK;
}
