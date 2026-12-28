#include "clock_face.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "tank_scene_internal.h"
#include "tank_theme.h"

#define CF_TAG "clock_face"

/*
 * M3.14 表盘绘制：与 tools/clock_face_preview.py 同一套坐标/颜色/半径表。
 * 性能设计（ESP32-S3 FPU 无硬件除法/开方/取整，sqrtf/floorf/... 都是库调用）：
 *  - 逐像素只在 RGB565 空间做整数运算；
 *  - 径向渐变查 r4 = 4*r² 表；行/列相关项提到循环外；
 *  - 圆/环/等宽胶囊用平方距离线性化近似覆盖率，不逐像素开方；
 *  - 圆角方形/八边形用整数 SDF（仅圆角处快速开方）；橡树数显表盘合并为单遍扫描；
 *  - 翡翠盘放射纹映射表首次烘焙时一次性生成（PSRAM），之后逐像素查表。
 */

#define CF_W TS_W
#define CF_H TS_H
#define CF_CX 180.0f
#define CF_CY 180.0f
#define CF_PI 3.14159265f

#define CF_RLUT_N 1920 /* 覆盖 r ≤ 175 px（索引 = r4 >> 6 = r² / 16） */

typedef struct {
    float x, y;
} pt_t;

typedef struct {
    const char *id;
    const char *name;
} clk_style_desc_t;

static const clk_style_desc_t k_styles[CLK_STYLE_COUNT] = {
    {"emerald_diver", "翡翠潜水"},
    {"panda_chrono", "熊猫计时"},
    {"octagon_sport", "八角运动"},
    {"oak_digital", "橡树数显"},
    {"mrg_gassan", "MR-G 月山"},
};

const char *clk_style_id(int idx)
{
    return (idx >= 0 && idx < CLK_STYLE_COUNT) ? k_styles[idx].id : "?";
}

const char *clk_style_name(int idx)
{
    return (idx >= 0 && idx < CLK_STYLE_COUNT) ? k_styles[idx].name : "?";
}

int clk_style_find(const char *id)
{
    if (!id) {
        return -1;
    }
    for (int i = 0; i < CLK_STYLE_COUNT; i++) {
        if (strcmp(k_styles[i].id, id) == 0) {
            return i;
        }
    }
    return -1;
}

/* ---------------- RGB888 工具（仅 LUT 预计算用） ---------------- */
static inline int cl255(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static inline uint32_t mk_rgb(int r, int g, int b)
{
    return ((uint32_t)cl255(r) << 16) | ((uint32_t)cl255(g) << 8) | (uint32_t)cl255(b);
}

static inline uint16_t c565(uint32_t rgb)
{
    int r = (int)((rgb >> 16) & 0xFF), g = (int)((rgb >> 8) & 0xFF), b = (int)(rgb & 0xFF);
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static inline uint16_t rgb565(int r, int g, int b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static inline uint32_t mix_rgb(uint32_t a, uint32_t b, float t)
{
    if (t <= 0.0f) {
        return a;
    }
    if (t >= 1.0f) {
        return b;
    }
    int ar = (int)((a >> 16) & 255), ag = (int)((a >> 8) & 255), ab = (int)(a & 255);
    int br = (int)((b >> 16) & 255), bg = (int)((b >> 8) & 255), bb = (int)(b & 255);
    return mk_rgb((int)(ar + (br - ar) * t + 0.5f), (int)(ag + (bg - ag) * t + 0.5f),
                  (int)(ab + (bb - ab) * t + 0.5f));
}

static inline uint32_t mul_rgb(uint32_t c, float k)
{
    return mk_rgb((int)(((c >> 16) & 255) * k + 0.5f), (int)(((c >> 8) & 255) * k + 0.5f),
                  (int)((c & 255) * k + 0.5f));
}

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* ---------------- RGB565 逐像素整数运算 ---------------- */
static inline uint16_t pk565(int r, int g, int b)
{
    r = r < 0 ? 0 : (r > 31 ? 31 : r);
    g = g < 0 ? 0 : (g > 63 ? 63 : g);
    b = b < 0 ? 0 : (b > 31 ? 31 : b);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* 565 线性插值 t 0..256 */
static inline uint16_t mix565(uint16_t a, uint16_t b, int t)
{
    if (t <= 0) {
        return a;
    }
    if (t >= 256) {
        return b;
    }
    int it = 256 - t;
    return pk565(((((a >> 11) & 0x1F) * it + ((b >> 11) & 0x1F) * t + 128) >> 8),
                 ((((a >> 5) & 0x3F) * it + ((b >> 5) & 0x3F) * t + 128) >> 8),
                 (((a & 0x1F) * it + (b & 0x1F) * t + 128) >> 8));
}

/* 565 乘 k256/256（k256 可略大于 256） */
static inline uint16_t mul565(uint16_t c, int k256)
{
    return pk565((((c >> 11) & 0x1F) * k256 + 128) >> 8, (((c >> 5) & 0x3F) * k256 + 128) >> 8,
                 ((c & 0x1F) * k256 + 128) >> 8);
}

/* 565 加 RGB888 偏移量（等价于在 888 空间相加后再转 565） */
static inline uint16_t add565(uint16_t c, int dr888, int dg888, int db888)
{
    if (dr888 < 0) {
        dr888 = 0;
    }
    if (dg888 < 0) {
        dg888 = 0;
    }
    if (db888 < 0) {
        db888 = 0;
    }
    return pk565((((c >> 11) & 0x1F) + ((dr888 * 31) >> 8)), (((c >> 5) & 0x3F) + ((dg888 * 63) >> 8)),
                 ((c & 0x1F) + ((db888 * 31) >> 8)));
}

/* 565 目标缓冲 alpha 混合（a 0..256）；a>=256 直接写，不读旧值 */
static inline void bl_px(uint16_t *p, uint16_t c, int a)
{
    if (a <= 0) {
        return;
    }
    if (a >= 256) {
        *p = c;
        return;
    }
    uint16_t d = *p;
    int ia = 256 - a;
    int r = (((d >> 11) & 0x1F) * ia + ((c >> 11) & 0x1F) * a) >> 8;
    int g = (((d >> 5) & 0x3F) * ia + ((c >> 5) & 0x3F) * a) >> 8;
    int b = ((d & 0x1F) * ia + (c & 0x1F) * a) >> 8;
    *p = (uint16_t)((r << 11) | (g << 5) | b);
}

/* ---------------- 快速浮点近似（无库调用） ---------------- */
static inline float fast_rcp(float x)
{
    union {
        float f;
        uint32_t i;
    } u;
    u.f = x;
    u.i = 0x7EF311C3u - u.i;
    float r = u.f;
    r = r * (2.0f - x * r);
    r = r * (2.0f - x * r);
    return r;
}

static inline float fast_sqrt(float x)
{
    if (x <= 0.0f) {
        return 0.0f;
    }
    union {
        float f;
        uint32_t i;
    } u;
    u.f = x;
    u.i = 0x5F3759DFu - (u.i >> 1);
    float r = u.f;
    float h = 0.5f * x;
    r = r * (1.5f - h * r * r);
    r = r * (1.5f - h * r * r);
    return x * r;
}

static inline float fast_sin(float a)
{
    int k = (int)(a * 0.159154943092f); /* 硬件 trunc.s，替代 floorf 库调用 */
    a -= 6.28318530718f * (float)k;
    if (a > 3.14159265f) {
        a -= 6.28318530718f;
    } else if (a < -3.14159265f) {
        a += 6.28318530718f;
    }
    float sgn = 1.0f;
    if (a < 0.0f) {
        a = -a;
        sgn = -1.0f;
    }
    if (a > 1.5707963f) {
        a = 3.14159265f - a;
    }
    float x2 = a * a;
    return sgn * a * (1.0f - x2 * (0.16666667f - x2 * (0.00833333f - x2 * 0.0001984f)));
}

static inline float fast_atan2(float y, float x)
{
    float ax = fabsf(x), ay = fabsf(y);
    float a = (ax >= ay) ? (ay * fast_rcp(ax + 1e-6f)) : (ax * fast_rcp(ay + 1e-6f));
    float s = a * a;
    float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) {
        r = 1.57079637f - r;
    }
    if (x < 0.0f) {
        r = 3.14159274f - r;
    }
    if (y < 0.0f) {
        r = -r;
    }
    return r;
}

static inline pt_t polar(float ang_deg, float r)
{
    float a = ang_deg * (CF_PI / 180.0f);
    pt_t p = {CF_CX + sinf(a) * r, CF_CY - cosf(a) * r};
    return p;
}

/* ---------------- 整数 SDF（8 倍子像素单位，1 px = 8） ---------------- */
/* 圆角方形：ax8/ay8 为 |8*(x+0.5-cx)|、|8*(y+0.5-cy)|，hs8/cr8 为 8*hs、8*cr；返回 8*sdf */
static inline int rrect_s8(int ax8, int ay8, int hs8, int cr8)
{
    int qx = ax8 - (hs8 - cr8);
    int qy = ay8 - (hs8 - cr8);
    int m = qx > qy ? qx : qy;
    int base = (m < 0 ? m : 0) - cr8;
    if (qx <= 0) {
        if (qy <= 0) {
            return base;
        }
        return qy + base;
    }
    if (qy <= 0) {
        return qx + base;
    }
    return (int)fast_sqrt((float)(qx * qx + qy * qy)) + base;
}

/* 圆角矩形（宽高不同）：同 rrect_s8，hx8/hy8 为 8*半宽/半高 */
static inline int rrect_wh_s8(int ax8, int ay8, int hx8, int hy8, int cr8)
{
    int qx = ax8 - (hx8 - cr8);
    int qy = ay8 - (hy8 - cr8);
    int m = qx > qy ? qx : qy;
    int base = (m < 0 ? m : 0) - cr8;
    if (qx <= 0) {
        if (qy <= 0) {
            return base;
        }
        return qy + base;
    }
    if (qy <= 0) {
        return qx + base;
    }
    return (int)fast_sqrt((float)(qx * qx + qy * qy)) + base;
}

/* ---------------- 绘制原语 ---------------- */
/* 圆盘：用 (r² - d²)/(2r) ≈ r - d 线性化覆盖率，不开方 */
static void fill_disc(uint16_t *buf, float cx, float cy, float r, uint16_t col, int a)
{
    int x0 = (int)(cx - r - 1.5f), x1 = (int)(cx + r + 1.5f) + 1;
    int y0 = (int)(cy - r - 1.5f), y1 = (int)(cy + r + 1.5f) + 1;
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > CF_W - 1) {
        x1 = CF_W - 1;
    }
    if (y1 > CF_H - 1) {
        y1 = CF_H - 1;
    }
    if (x0 > x1 || y0 > y1) {
        return;
    }
    float r2 = r * r;
    float inv2r = fast_rcp(2.0f * r);
    for (int y = y0; y <= y1; y++) {
        float dy = (float)y + 0.5f - cy;
        float dy2 = dy * dy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        float dx = (float)x0 + 0.5f - cx;
        for (int x = x0; x <= x1; x++, dx += 1.0f) {
            float cov = (r2 - (dx * dx + dy2)) * inv2r + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            int al = cov >= 1.0f ? a : (int)(cov * (float)a + 0.5f);
            if (al > 0) {
                bl_px(&row[x], col, al);
            }
        }
    }
}

/* 圆环：内外边界覆盖率均用平方距离线性化近似，不开方 */
static void fill_ring(uint16_t *buf, float cx, float cy, float r0, float r1, uint16_t col, int a)
{
    float r1s = r1 + 1.5f;
    float r0s = r0 - 1.5f;
    if (r0s < 0.0f) {
        r0s = 0.0f;
    }
    int x0 = (int)(cx - r1s), x1 = (int)(cx + r1s) + 1;
    int y0 = (int)(cy - r1s), y1 = (int)(cy + r1s) + 1;
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > CF_W - 1) {
        x1 = CF_W - 1;
    }
    if (y1 > CF_H - 1) {
        y1 = CF_H - 1;
    }
    if (x0 > x1 || y0 > y1) {
        return;
    }
    float r0_2 = r0 * r0, r1_2 = r1 * r1;
    float r0s2 = r0s * r0s, r1s2 = r1s * r1s;
    float inv2r0 = fast_rcp(2.0f * r0), inv2r1 = fast_rcp(2.0f * r1);
    for (int y = y0; y <= y1; y++) {
        float dy = (float)y + 0.5f - cy;
        float dy2 = dy * dy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        float dx = (float)x0 + 0.5f - cx;
        for (int x = x0; x <= x1; x++, dx += 1.0f) {
            float d2 = dx * dx + dy2;
            if (d2 < r0s2 || d2 > r1s2) {
                continue;
            }
            float c0 = (d2 - r0_2) * inv2r0;
            float c1 = (r1_2 - d2) * inv2r1;
            float cov = (c0 < c1 ? c0 : c1) + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            int al = cov >= 1.0f ? a : (int)(cov * (float)a + 0.5f);
            if (al > 0) {
                bl_px(&row[x], col, al);
            }
        }
    }
}

/* 胶囊（圆头线段）：等宽用平方距离线性化（无开方），锥形退回精确开方 */
static void capsule(uint16_t *buf, float x0, float y0, float x1, float y1, float w0, float w1, uint16_t col, int a)
{
    float ex = x1 - x0, ey = y1 - y0;
    float l2 = ex * ex + ey * ey;
    float wm = (w0 > w1 ? w0 : w1) + 1.5f;
    int bx0 = (int)((x0 < x1 ? x0 : x1) - wm) - 1, bx1 = (int)((x0 > x1 ? x0 : x1) + wm) + 1;
    int by0 = (int)((y0 < y1 ? y0 : y1) - wm) - 1, by1 = (int)((y0 > y1 ? y0 : y1) + wm) + 1;
    if (bx0 < 0) {
        bx0 = 0;
    }
    if (by0 < 0) {
        by0 = 0;
    }
    if (bx1 > CF_W - 1) {
        bx1 = CF_W - 1;
    }
    if (by1 > CF_H - 1) {
        by1 = CF_H - 1;
    }
    if (bx0 > bx1 || by0 > by1) {
        return;
    }
    float inv = l2 > 1e-9f ? fast_rcp(l2) : 0.0f;
    bool cw = (w0 == w1);
    float r2c = w0 * w0;
    float inv2r = cw ? fast_rcp(2.0f * w0) : 0.0f;
    float dw = w1 - w0;
    for (int y = by0; y <= by1; y++) {
        float py = (float)y + 0.5f - y0;
        uint16_t *row = &buf[(size_t)y * CF_W];
        float px = (float)bx0 + 0.5f - x0;
        float b = px * ex + py * ey;
        for (int x = bx0; x <= bx1; x++, px += 1.0f, b += ex) {
            float t = b * inv;
            if (t < 0.0f) {
                t = 0.0f;
            } else if (t > 1.0f) {
                t = 1.0f;
            }
            float qx = px - ex * t, qy = py - ey * t;
            float d2 = qx * qx + qy * qy;
            float cov;
            if (cw) {
                cov = (r2c - d2) * inv2r + 0.5f;
            } else {
                cov = w0 + dw * t - fast_sqrt(d2) + 0.5f;
            }
            if (cov <= 0.0f) {
                continue;
            }
            int al = cov >= 1.0f ? a : (int)(cov * (float)a + 0.5f);
            if (al > 0) {
                bl_px(&row[x], col, al);
            }
        }
    }
}

/* 凸多边形（顶点顺时针或逆时针均可；SDF 用边半平面近似） */
static void poly(uint16_t *buf, const float *pts, int n, uint16_t col, int a)
{
    float cx = 0.0f, cy = 0.0f;
    for (int i = 0; i < n; i++) {
        cx += pts[i * 2];
        cy += pts[i * 2 + 1];
    }
    cx /= (float)n;
    cy /= (float)n;
    float ax[8], ay[8], nx[8], ny[8];
    int ne = 0;
    for (int i = 0; i < n; i++) {
        float x0 = pts[i * 2], y0 = pts[i * 2 + 1];
        float x1 = pts[((i + 1) % n) * 2], y1 = pts[((i + 1) % n) * 2 + 1];
        float ex = x1 - x0, ey = y1 - y0;
        float l = fast_sqrt(ex * ex + ey * ey);
        if (l < 1e-6f) {
            continue;
        }
        float invl = fast_rcp(l);
        float ux = ey * invl, uy = -ex * invl;
        if ((x0 - cx) * ux + (y0 - cy) * uy < 0.0f) {
            ux = -ux;
            uy = -uy;
        }
        ax[ne] = x0;
        ay[ne] = y0;
        nx[ne] = ux;
        ny[ne] = uy;
        ne++;
    }
    float minx = pts[0], maxx = pts[0], miny = pts[1], maxy = pts[1];
    for (int i = 1; i < n; i++) {
        if (pts[i * 2] < minx) {
            minx = pts[i * 2];
        }
        if (pts[i * 2] > maxx) {
            maxx = pts[i * 2];
        }
        if (pts[i * 2 + 1] < miny) {
            miny = pts[i * 2 + 1];
        }
        if (pts[i * 2 + 1] > maxy) {
            maxy = pts[i * 2 + 1];
        }
    }
    int bx0 = (int)(minx - 1.5f), bx1 = (int)(maxx + 1.5f) + 1;
    int by0 = (int)(miny - 1.5f), by1 = (int)(maxy + 1.5f) + 1;
    if (bx0 < 0) {
        bx0 = 0;
    }
    if (by0 < 0) {
        by0 = 0;
    }
    if (bx1 > CF_W - 1) {
        bx1 = CF_W - 1;
    }
    if (by1 > CF_H - 1) {
        by1 = CF_H - 1;
    }
    for (int y = by0; y <= by1; y++) {
        float py = (float)y + 0.5f;
        uint16_t *row = &buf[(size_t)y * CF_W];
        float px = (float)bx0 + 0.5f;
        for (int x = bx0; x <= bx1; x++, px += 1.0f) {
            float sd = -1e9f;
            for (int e = 0; e < ne; e++) {
                float d = (px - ax[e]) * nx[e] + (py - ay[e]) * ny[e];
                if (d > sd) {
                    sd = d;
                }
            }
            float cov = 0.5f - sd;
            if (cov <= 0.0f) {
                continue;
            }
            int al = cov >= 1.0f ? a : (int)(cov * (float)a + 0.5f);
            if (al > 0) {
                bl_px(&row[x], col, al);
            }
        }
    }
}

/* 日期窗 5x7 点阵数字（缩放 2x → 10x14，两位共 22 px） */
static const uint8_t k_dig[11][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, /* 0 */
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* 1 */
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, /* 2 */
    {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}, /* 3 */
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, /* 4 */
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}, /* 5 */
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, /* 6 */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, /* 7 */
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, /* 8 */
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}, /* 9 */
    {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}, /* - */
};

static int dig_index(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    return ch == '-' ? 10 : -1;
}

/* 两位点阵数字（5x7 放大 2x，居中于 (cx,cy)） */
static void draw_day_digits(uint16_t *buf, float cx, float cy, int day, bool valid, uint16_t ink)
{
    char txt[3];
    if (valid && day >= 1 && day <= 31) {
        snprintf(txt, sizeof(txt), "%02d", day);
    } else {
        snprintf(txt, sizeof(txt), "--");
    }
    const int scale = 2, cw = 10, gap = 2;
    int tx0 = (int)lroundf(cx - 11.0f);
    int ty0 = (int)lroundf(cy - 7.0f);
    for (int i = 0; i < 2; i++) {
        int di = dig_index(txt[i]);
        if (di < 0) {
            continue;
        }
        for (int ry = 0; ry < 7; ry++) {
            uint8_t bits = k_dig[di][ry];
            for (int cxi = 0; cxi < 5; cxi++) {
                if (bits & (1u << (4 - cxi))) {
                    int px0 = tx0 + i * (cw + gap) + cxi * scale;
                    int py0 = ty0 + ry * scale;
                    for (int yy = 0; yy < scale; yy++) {
                        uint16_t *row = &buf[(size_t)(py0 + yy) * CF_W];
                        for (int xx = 0; xx < scale; xx++) {
                            if ((unsigned)(px0 + xx) < (unsigned)CF_W) {
                                row[px0 + xx] = ink;
                            }
                        }
                    }
                }
            }
        }
    }
}

static void draw_date(uint16_t *buf, float cx, float cy, int day, bool valid, uint16_t frame, uint16_t bg,
                      uint16_t ink)
{
    int x0 = (int)(cx - 16.5f), x1 = (int)(cx + 16.5f) + 1;
    int y0 = (int)(cy - 14.5f), y1 = (int)(cy + 14.5f) + 1;
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > CF_W - 1) {
        x1 = CF_W - 1;
    }
    if (y1 > CF_H - 1) {
        y1 = CF_H - 1;
    }
    for (int y = y0; y <= y1; y++) {
        uint16_t *row = &buf[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy;
            int ax8 = (int)(fabsf(dx) * 8.0f + 0.5f), ay8 = (int)(fabsf(dy) * 8.0f + 0.5f);
            int s_out = rrect_s8(ax8, ay8, 112, 28); /* 14*8, 3.5*8 */
            int cov = 128 - 32 * s_out;
            if (cov <= 0) {
                continue;
            }
            if (cov > 256) {
                cov = 256;
            }
            int s_in = rrect_s8(ax8, ay8, 98, 20); /* 12.2*8≈98, 2.5*8=20 */
            bl_px(&row[x], (s_in < -2) ? bg : frame, cov);
        }
    }
    draw_day_digits(buf, cx, cy, day, valid, ink);
}

/* 时标：钢底棒 + 夜光芯（沿径向 r0..r1） */
static void bake_rect_marker(uint16_t *buf, float ang, float r0, float r1, float hw, uint16_t steel, uint16_t lume,
                             float lume_in)
{
    pt_t a = polar(ang, r0), b = polar(ang, r1);
    capsule(buf, a.x, a.y, b.x, b.y, hw, hw, steel, 256);
    pt_t c = polar(ang, r0 + lume_in), d = polar(ang, r1 - lume_in);
    capsule(buf, c.x, c.y, d.x, d.y, hw * 0.55f, hw * 0.55f, lume, 256);
}

/* 时标：双杆（垂直径向偏移 ±off） */
static void bake_bar_marker(uint16_t *buf, float ang, float r0, float r1, float off, float hw, uint16_t steel,
                            uint16_t lume)
{
    pt_t a = polar(ang, r0), b = polar(ang, r1);
    float rad = ang * (CF_PI / 180.0f);
    float px = cosf(rad), py = sinf(rad);
    for (int s = -1; s <= 1; s += 2) {
        float ox = px * off * (float)s, oy = py * off * (float)s;
        capsule(buf, a.x + ox, a.y + oy, b.x + ox, b.y + oy, hw, hw, steel, 256);
        capsule(buf, a.x + ox, a.y + oy, b.x + ox, b.y + oy, hw * 0.55f, hw * 0.55f, lume, 256);
    }
}

/* ---------------- 预计算表 ---------------- */
static uint16_t s_rlut[CF_RLUT_N]; /* 径向渐变（按 r4>>6 索引） */
static int8_t s_sun[720];          /* 翡翠潜水：角度放射纹调制（0.5° 步进） */
static int8_t *s_sunmap;           /* 翡翠潜水：放射纹映射表 360x360（PSRAM，仅首次生成） */
static bool s_sunmap_tried;
static uint16_t s_steel_lut[1440]; /* 八角运动：拉丝钢圈渐变（按 dx2+dy2+719 索引） */
static int16_t s_kx[CF_W];         /* 八角运动：棋盘格纹 x 分量（含 256 缩放） */
static uint16_t s_oak_face[8];     /* 橡树数显：八角表圈 8 个切面的基色 */
static uint8_t s_oak_hl[8];        /* 橡树数显：外缘倒角高光强度（按切面） */
static float s_dxf[CF_W];          /* 列坐标浮点表 */
static uint8_t s_oct_sp[581];      /* 八角运动：斜向高光 LUT（按 w+290 索引） */
static int32_t s_oct_sx[CF_W];     /* 八角运动：高光 x 分量 594*dx2 */
static int8_t s_oct_tex2[CF_W];    /* 八角运动：拉丝纹理 x 相位项 */
static bool s_shared_inited;

static void init_shared_tables(void)
{
    if (s_shared_inited) {
        return;
    }
    s_shared_inited = true;
    for (int x = 0; x < CF_W; x++) {
        float dx = (float)(2 * x - 359) * 0.5f;
        s_dxf[x] = dx;
        s_oct_sx[x] = 594 * (2 * x - 359);
        s_oct_tex2[x] = (int8_t)lroundf(5.12f * fast_sin(dx * 1.7f + 0.7f));
    }
    for (int i = 0; i < 581; i++) {
        float w = (float)(i - 290);
        float u = w * (1.0f / 30.0f);
        s_oct_sp[i] = (uint8_t)(26.0f * fast_rcp(1.0f + u * u * 1.4f) + 0.5f);
    }
}

static void build_rlut_emerald(void)
{
    const uint32_t c_in = mk_rgb(11, 74, 60), c_out = mk_rgb(7, 46, 38);
    const uint32_t c0 = mk_rgb(28, 122, 92), c1 = mk_rgb(11, 60, 46);
    for (int i = 0; i < CF_RLUT_N; i++) {
        float d = fast_sqrt((float)i * 16.0f + 8.0f);
        uint32_t c;
        if (d <= 140.6f) {
            c = mix_rgb(c0, c1, clampf(d / 140.0f, 0.0f, 1.0f));
        } else {
            c = mix_rgb(c_in, c_out, clampf((d - 140.0f) / 28.0f, 0.0f, 1.0f));
        }
        s_rlut[i] = c565(c);
    }
    for (int i = 0; i < 720; i++) {
        float a = (-180.0f + ((float)i + 0.5f) * 0.5f) * (CF_PI / 180.0f);
        int v = (int)lroundf(14.08f * fast_sin(a * 72.0f) + 5.63f * fast_sin(a * 5.0f + 1.3f));
        if (v > 127) {
            v = 127;
        } else if (v < -127) {
            v = -127;
        }
        s_sun[i] = (int8_t)v;
    }
}

/* 首次翡翠烘焙时生成整屏放射纹调制表（约 78k 像素 atan2，一次性） */
static void ensure_sunmap(void)
{
    if (s_sunmap_tried) {
        return;
    }
    s_sunmap_tried = true;
    s_sunmap = (int8_t *)heap_caps_malloc((size_t)CF_W * CF_H, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_sunmap) {
        ESP_LOGW(CF_TAG, "sunmap alloc failed: fallback to per-pixel atan2");
        return;
    }
    for (int y = 0; y < CF_H; y++) {
        int dy2 = 2 * y - 359;
        float dy = (float)dy2 * 0.5f;
        int8_t *m = &s_sunmap[(size_t)y * CF_W];
        for (int x = 0; x < CF_W; x++) {
            int dx2 = 2 * x - 359;
            int r4 = dx2 * dx2 + dy2 * dy2;
            if (r4 > 79073) {
                m[x] = 0;
                continue;
            }
            float a = fast_atan2(dy, (float)dx2 * 0.5f);
            int ai = (int)((a + CF_PI) * 114.59156f);
            if (ai < 0) {
                ai = 0;
            } else if (ai > 719) {
                ai = 719;
            }
            m[x] = s_sun[ai];
        }
    }
}

static void build_rlut_panda(void)
{
    for (int i = 0; i < CF_RLUT_N; i++) {
        float d = fast_sqrt((float)i * 16.0f + 8.0f);
        uint32_t c;
        if (d <= 140.6f) {
            c = mix_rgb(mk_rgb(241, 239, 232), mk_rgb(217, 215, 207), clampf(d / 140.0f, 0.0f, 1.0f));
            c = mul_rgb(c, 1.0f + 0.010f * fast_sin(d * 2.4f));
        } else {
            c = mix_rgb(mk_rgb(22, 24, 27), mk_rgb(13, 14, 16), clampf((d - 140.0f) / 28.0f, 0.0f, 1.0f));
        }
        s_rlut[i] = c565(c);
    }
}

static void build_tables_octagon(void)
{
    const uint32_t d0 = mk_rgb(15, 26, 38), d1 = mk_rgb(6, 11, 18);
    const uint32_t s0 = mk_rgb(116, 122, 128), s1 = mk_rgb(182, 188, 192);
    for (int i = 0; i < CF_RLUT_N; i++) {
        float d = fast_sqrt((float)i * 16.0f + 8.0f);
        s_rlut[i] = c565(mix_rgb(d0, d1, clampf(d / 136.0f, 0.0f, 1.0f)));
    }
    for (int i = 0; i < 1440; i++) {
        float s = (float)(i - 719) * 0.5f;
        float t = clampf(s * (1.0f / (2.0f * 170.0f * 0.72f)) + 0.5f, 0.0f, 1.0f);
        s_steel_lut[i] = c565(mix_rgb(s0, s1, t));
    }
    for (int x = 0; x < CF_W; x++) {
        s_kx[x] = (int16_t)(21.76f * fast_sin(CF_PI * s_dxf[x] / 6.0f) * 256.0f);
    }
}

static void build_tables_oak(void)
{
    const uint32_t d0 = mk_rgb(11, 14, 13), d1 = mk_rgb(23, 27, 23);
    for (int i = 0; i < CF_RLUT_N; i++) {
        float d = fast_sqrt((float)i * 16.0f + 8.0f);
        s_rlut[i] = c565(mix_rgb(d0, d1, clampf(d / 136.0f, 0.0f, 1.0f)));
    }
    const uint32_t bd = mk_rgb(36, 44, 34), bl = mk_rgb(98, 108, 88);
    /* 8 个切面的光照亮度：法线 0°/90°/180°/270°/45°/135°/225°/315°，左上光源 (L=-0.50,-0.86) */
    static const float lum[8] = {0.25f, 0.07f, 0.75f, 0.93f, 0.02f, 0.3725f, 0.98f, 0.6275f};
    for (int i = 0; i < 8; i++) {
        s_oak_face[i] = c565(mix_rgb(bd, bl, lum[i]));
        s_oak_hl[i] = (uint8_t)(24.0f * lum[i] + 0.5f);
    }
}

/* ---------------- 静态表盘烘焙 ---------------- */
static void bake_emerald(uint16_t *bg, int mday, bool valid)
{
    init_shared_tables();
    build_rlut_emerald();
    ensure_sunmap();
    int iy0 = (int)floorf(CF_CY - 169.0f), iy1 = (int)ceilf(CF_CY + 169.0f);
    if (iy0 < 0) {
        iy0 = 0;
    }
    if (iy1 > CF_H - 1) {
        iy1 = CF_H - 1;
    }
    for (int y = iy0; y <= iy1; y++) {
        int dy2 = 2 * y - 359;
        int dy4 = dy2 * dy2;
        const int8_t *smp = s_sunmap ? &s_sunmap[(size_t)y * CF_W] : NULL;
        uint16_t *row = &bg[(size_t)y * CF_W];
        for (int x = 0; x < CF_W; x++) {
            int dx2 = 2 * x - 359;
            int r4 = dx2 * dx2 + dy4;
            if (r4 > 113973) {
                continue;
            }
            if (r4 <= 79073) { /* d <= 140.6：表盘内盘 */
                uint16_t c = s_rlut[r4 >> 6];
                if (smp) {
                    c = mul565(c, 256 + (int)smp[x]);
                } else {
                    float a = fast_atan2((float)dy2 * 0.5f, (float)dx2 * 0.5f);
                    int ai = (int)((a + CF_PI) * 114.59156f);
                    if (ai < 0) {
                        ai = 0;
                    } else if (ai > 719) {
                        ai = 719;
                    }
                    c = mul565(c, 256 + (int)s_sun[ai]);
                }
                int cov = 256;
                if (r4 > 77841) {
                    float d = fast_sqrt((float)r4) * 0.5f;
                    float cv = 140.0f - d + 0.5f;
                    if (cv <= 0.0f) {
                        continue;
                    }
                    cov = (int)(cv * 256.0f + 0.5f);
                }
                bl_px(&row[x], c, cov);
            } else if (r4 >= 80203) { /* d >= 141.6：外圈 */
                if (r4 >= 113569) {
                    continue;
                }
                uint16_t c = s_rlut[r4 >> 6];
                int cov = 256;
                if (r4 > 112225) {
                    float d = fast_sqrt((float)r4) * 0.5f;
                    float cv = 168.0f - d + 0.5f;
                    cov = (int)(cv * 256.0f + 0.5f);
                    if (cov <= 0) {
                        continue;
                    }
                }
                bl_px(&row[x], c, cov);
            }
        }
    }
    fill_ring(bg, CF_CX, CF_CY, 140.0f, 141.6f, rgb565(5, 26, 21), (int)(0.9f * 256.0f));
    fill_ring(bg, CF_CX, CF_CY, 166.2f, 168.0f, rgb565(30, 96, 80), (int)(0.7f * 256.0f));
    /* 刻度圈 60 条分钟线 + 12 点夜光珠 */
    for (int k = 1; k < 60; k++) {
        float ang = (float)k * 6.0f;
        if (k % 5 == 0) {
            pt_t a = polar(ang, 146.0f), b = polar(ang, 162.5f);
            capsule(bg, a.x, a.y, b.x, b.y, 1.5f, 1.5f, rgb565(224, 234, 228), (int)(0.95f * 256.0f));
        } else {
            pt_t a = polar(ang, 150.0f), b = polar(ang, 162.0f);
            capsule(bg, a.x, a.y, b.x, b.y, 0.75f, 0.75f, rgb565(175, 198, 188), (int)(0.65f * 256.0f));
        }
    }
    pt_t pearl = polar(0.0f, 153.5f);
    fill_disc(bg, pearl.x, pearl.y, 6.8f, rgb565(24, 92, 74), (int)(0.9f * 256.0f));
    fill_disc(bg, pearl.x, pearl.y, 5.0f, rgb565(232, 246, 234), 256);
    fill_disc(bg, pearl.x - 1.2f, pearl.y - 1.2f, 2.6f, rgb565(248, 255, 250), 180);
    /* 时标 1..11（3 点让位日期窗）+ 12 点倒三角 */
    const uint16_t steel = rgb565(200, 212, 208), lume = rgb565(207, 233, 214);
    for (int h = 1; h < 12; h++) {
        if (h == 3) {
            continue;
        }
        bake_rect_marker(bg, (float)h * 30.0f, 108.0f, 126.0f, 4.5f, steel, lume, 1.5f);
    }
    pt_t t0 = polar(0.0f, 110.0f), t1 = polar(-5.6f, 132.0f), t2 = polar(5.6f, 132.0f);
    float tp[6] = {t0.x, t0.y, t1.x, t1.y, t2.x, t2.y};
    poly(bg, tp, 3, steel, 256);
    t0 = polar(0.0f, 115.0f);
    t1 = polar(-3.4f, 129.0f);
    t2 = polar(3.4f, 129.0f);
    float tl[6] = {t0.x, t0.y, t1.x, t1.y, t2.x, t2.y};
    poly(bg, tl, 3, lume, 256);
    draw_date(bg, 272.0f, 180.0f, mday, valid, rgb565(150, 160, 158), rgb565(242, 244, 241), rgb565(18, 22, 20));
}

static void bake_panda(uint16_t *bg, int mday, bool valid)
{
    (void)mday;
    (void)valid;
    init_shared_tables();
    build_rlut_panda();
    int iy0 = (int)floorf(CF_CY - 169.0f), iy1 = (int)ceilf(CF_CY + 169.0f);
    if (iy0 < 0) {
        iy0 = 0;
    }
    if (iy1 > CF_H - 1) {
        iy1 = CF_H - 1;
    }
    for (int y = iy0; y <= iy1; y++) {
        int dy2 = 2 * y - 359;
        int dy4 = dy2 * dy2;
        uint16_t *row = &bg[(size_t)y * CF_W];
        for (int x = 0; x < CF_W; x++) {
            int dx2 = 2 * x - 359;
            int r4 = dx2 * dx2 + dy4;
            if (r4 > 113973) {
                continue;
            }
            if (r4 <= 79073) { /* d <= 140.6：象牙白盘面 */
                uint16_t c = s_rlut[r4 >> 6];
                int cov = 256;
                if (r4 > 77841) {
                    float d = fast_sqrt((float)r4) * 0.5f;
                    float cv = 140.0f - d + 0.5f;
                    if (cv <= 0.0f) {
                        continue;
                    }
                    cov = (int)(cv * 256.0f + 0.5f);
                }
                bl_px(&row[x], c, cov);
            } else if (r4 >= 79750) { /* d >= 141.2：黑色外圈 */
                if (r4 >= 113569) {
                    continue;
                }
                uint16_t c = s_rlut[r4 >> 6];
                int cov = 256;
                if (r4 > 112225) {
                    float d = fast_sqrt((float)r4) * 0.5f;
                    float cv = 168.0f - d + 0.5f;
                    cov = (int)(cv * 256.0f + 0.5f);
                    if (cov <= 0) {
                        continue;
                    }
                }
                bl_px(&row[x], c, cov);
            }
        }
    }
    fill_ring(bg, CF_CX, CF_CY, 139.0f, 141.2f, rgb565(186, 189, 187), 256);
    fill_ring(bg, CF_CX, CF_CY, 166.4f, 168.0f, rgb565(54, 58, 62), (int)(0.7f * 256.0f));
    /* 测速圈刻度 + 12 点小三角 */
    for (int k = 1; k < 60; k++) {
        float ang = (float)k * 6.0f;
        if (k % 5 == 0) {
            pt_t a = polar(ang, 145.0f), b = polar(ang, 162.0f);
            capsule(bg, a.x, a.y, b.x, b.y, 1.25f, 1.25f, rgb565(228, 228, 222), (int)(0.95f * 256.0f));
        } else {
            pt_t a = polar(ang, 150.0f), b = polar(ang, 162.0f);
            capsule(bg, a.x, a.y, b.x, b.y, 0.65f, 0.65f, rgb565(170, 170, 168), (int)(0.65f * 256.0f));
        }
    }
    pt_t t0 = polar(0.0f, 147.0f), t1 = polar(-4.5f, 163.0f), t2 = polar(4.5f, 163.0f);
    float tp[6] = {t0.x, t0.y, t1.x, t1.y, t2.x, t2.y};
    poly(bg, tp, 3, rgb565(228, 228, 222), (int)(0.95f * 256.0f));
    /* 三个黑色副盘：9 点小秒 / 6 点分计 / 3 点 24h */
    const float sx[3] = {114.0f, 180.0f, 246.0f};
    const float sy[3] = {180.0f, 246.0f, 180.0f};
    for (int i = 0; i < 3; i++) {
        fill_disc(bg, sx[i], sy[i], 31.0f, rgb565(17, 19, 21), 256);
        fill_disc(bg, sx[i], sy[i], 20.0f, rgb565(22, 25, 28), 160);
        fill_ring(bg, sx[i], sy[i], 30.6f, 33.2f, rgb565(165, 169, 169), 256);
        for (int k = 0; k < 12; k++) {
            float a = (float)k * 30.0f * (CF_PI / 180.0f);
            float ux = sinf(a), uy = -cosf(a);
            if (k % 3 == 0) {
                capsule(bg, sx[i] + ux * 22.0f, sy[i] + uy * 22.0f, sx[i] + ux * 29.0f, sy[i] + uy * 29.0f, 1.35f,
                        1.35f, rgb565(228, 226, 216), (int)(0.92f * 256.0f));
            } else {
                capsule(bg, sx[i] + ux * 25.0f, sy[i] + uy * 25.0f, sx[i] + ux * 29.0f, sy[i] + uy * 29.0f, 0.65f,
                        0.65f, rgb565(200, 198, 188), (int)(0.75f * 256.0f));
            }
        }
    }
    const uint16_t steel = rgb565(146, 151, 151), lume = rgb565(242, 242, 236);
    for (int h = 1; h < 12; h++) {
        bake_rect_marker(bg, (float)h * 30.0f, 104.0f, 128.0f, 4.0f, steel, lume, 1.8f);
    }
    bake_bar_marker(bg, 0.0f, 104.0f, 128.0f, 4.3f, 3.2f, steel, lume);
    fill_ring(bg, CF_CX, CF_CY, 139.6f, 140.6f, rgb565(96, 98, 96), (int)(0.9f * 256.0f));
}

/* 八角运动：平边外径 168（与其他表盘一致），八角斜角用 R=177 圆裁切收圆，
 * 8 个角沿圆屏边缘贴合（留 3 px 防切边）。 */
static void bake_octagon(uint16_t *bg, int mday, bool valid)
{
    init_shared_tables();
    build_tables_octagon();
    int iy0 = (int)floorf(CF_CY - 171.0f), iy1 = (int)ceilf(CF_CY + 171.0f);
    if (iy0 < 0) {
        iy0 = 0;
    }
    if (iy1 > CF_H - 1) {
        iy1 = CF_H - 1;
    }
    int ix0 = (int)floorf(CF_CX - 171.0f), ix1 = (int)ceilf(CF_CX + 171.0f);
    if (ix0 < 0) {
        ix0 = 0;
    }
    if (ix1 > CF_W - 1) {
        ix1 = CF_W - 1;
    }
    for (int y = iy0; y <= iy1; y++) {
        int dy2 = 2 * y - 359;
        int dy4 = dy2 * dy2;
        float dy = (float)dy2 * 0.5f;
        int ky256 = (int)(fast_sin(CF_PI * dy / 6.0f) * 256.0f);
        float phy = -0.35f * dy;
        int wy = 829 * dy2 - 69632;
        uint16_t *row = &bg[(size_t)y * CF_W];
        for (int x = ix0; x <= ix1; x++) {
            int dx2 = 2 * x - 359;
            int ax2 = dx2 < 0 ? -dx2 : dx2;
            int ay2 = dy2 < 0 ? -dy2 : dy2;
            int mx = ax2 > ay2 ? ax2 : ay2;
            int dg = ((ax2 + ay2) * 46341) >> 16;
            if (dg > mx) {
                mx = dg;
            }
            int cov_oct256 = 41856 - 128 * mx; /* 平边 apothem 163 px（mx=326 为边沿） */
            if (cov_oct256 <= 0) {
                continue;
            }
            if (cov_oct256 > 256) {
                cov_oct256 = 256;
            }
            int r4 = dx2 * dx2 + dy4;
            int near_edge = (mx > 320); /* 距平边 < 3 px */
            int cov_out256 = cov_oct256;
            if (r4 > 114921) { /* d > 169.5：外轮廓圆 R=170（可见区 r≈172，角部贴合不裁边） */
                float d = fast_sqrt((float)r4) * 0.5f;
                float cv = 170.5f - d;
                if (cv <= 0.0f) {
                    continue; /* d >= 170.5 */
                }
                if (d > 167.0f) {
                    near_edge = 1;
                }
                int covc = (int)(cv * 256.0f + 0.5f);
                if (covc > 256) {
                    covc = 256;
                }
                if (covc < cov_out256) {
                    cov_out256 = covc;
                }
            }
            if (r4 <= 74638) { /* d <= 136.6：深蓝棋盘纹内盘 */
                uint16_t c = s_rlut[r4 >> 6];
                c = mul565(c, 256 + ((s_kx[x] * ky256) >> 16));
                int covd = 256;
                if (r4 > 73441) {
                    float d = fast_sqrt((float)r4) * 0.5f;
                    float cv = 136.0f - d + 0.5f;
                    if (cv <= 0.0f) {
                        continue;
                    }
                    covd = (int)(cv * 256.0f + 0.5f);
                }
                bl_px(&row[x], c, (cov_out256 * covd) >> 8);
                continue;
            }
            if (r4 < 76729) {
                continue; /* d < 138.5，交给内唇 fill_ring */
            }
            /* 拉丝钢圈 */
            uint16_t c = s_steel_lut[(dx2 + dy2) + 719];
            int k256 = 256 + (int)(8.96f * fast_sin(0.55f * s_dxf[x] + phy)) + s_oct_tex2[x];
            c = mul565(c, k256);
            int idx = ((wy + s_oct_sx[x]) >> 11) + 290;
            if (idx < 0) {
                idx = 0;
            } else if (idx > 580) {
                idx = 580;
            }
            int sp = s_oct_sp[idx];
            c = add565(c, sp, sp, sp);
            if (near_edge) {
                c = add565(c, 22, 24, 26);
            }
            if (r4 < 79524) { /* d < 141.0：内唇阴影带 */
                c = mul565(c, 184);
            }
            bl_px(&row[x], c, cov_out256);
        }
    }
    fill_ring(bg, CF_CX, CF_CY, 136.0f, 138.4f, rgb565(52, 56, 62), (int)(0.95f * 256.0f));
    /* 8 颗六角螺丝（r=150，落在 163 平边内） */
    for (int k = 0; k < 8; k++) {
        float ang = (float)k * 45.0f;
        pt_t sc = polar(ang, 150.0f);
        float p1[12], p2[12];
        for (int j = 0; j < 6; j++) {
            float a = (ang + 30.0f + (float)j * 60.0f) * (CF_PI / 180.0f);
            p1[j * 2] = sc.x + cosf(a) * 7.2f;
            p1[j * 2 + 1] = sc.y + sinf(a) * 7.2f;
            p2[j * 2] = sc.x + cosf(a) * 6.2f;
            p2[j * 2 + 1] = sc.y + sinf(a) * 6.2f;
        }
        poly(bg, p1, 6, rgb565(52, 56, 60), 256);
        poly(bg, p2, 6, rgb565(192, 197, 200), 256);
        fill_disc(bg, sc.x, sc.y, 2.7f, rgb565(34, 38, 42), 256);
        fill_disc(bg, sc.x - 0.8f, sc.y - 0.8f, 1.1f, rgb565(150, 156, 160), 180);
    }
    const uint16_t steel = rgb565(190, 197, 202), lume = rgb565(205, 224, 240);
    for (int h = 1; h < 12; h++) {
        if (h == 3) {
            continue;
        }
        bake_rect_marker(bg, (float)h * 30.0f, 102.0f, 126.0f, 4.5f, steel, lume, 1.8f);
    }
    bake_bar_marker(bg, 0.0f, 104.0f, 126.0f, 4.4f, 3.3f, steel, lume);
    draw_date(bg, 270.0f, 180.0f, mday, valid, rgb565(156, 163, 169), rgb565(238, 240, 238), rgb565(18, 22, 28));
}

/* 橡树数显（军绿表圈农家橡树风格）：八角表壳（apothem 156、外接 168.8，完整落在圆屏可见区
 * r≈172 内、不裁边）+ 8 切面明暗 + 四角螺丝 + 炭黑细横纹盘面 + 粗白夜光时标 + 3 点位 LCD 日期窗。 */
static void bake_oak(uint16_t *bg, int mday, bool valid)
{
    init_shared_tables();
    build_tables_oak();
    for (int y = 0; y < CF_H; y++) {
        int dy2 = 2 * y - 359;
        int ay2 = dy2 < 0 ? -dy2 : dy2;
        float dy = (float)dy2 * 0.5f;
        int krow = 256 + (int)(11.52f * fast_sin(6.2831853f * ((dy + 1.5f) * 0.2f) + 1.5707963f) + 0.5f);
        uint16_t *row = &bg[(size_t)y * CF_W];
        for (int x = 0; x < CF_W; x++) {
            int dx2 = 2 * x - 359;
            int ax2 = dx2 < 0 ? -dx2 : dx2;
            int dg2 = ((ax2 + ay2) * 46341) >> 16;
            int hi = ax2, mid = ay2; /* 三个八边形投影的最大值与次大值（2px 单位） */
            if (mid > hi) {
                int t = hi;
                hi = mid;
                mid = t;
            }
            if (dg2 > hi) {
                mid = hi;
                hi = dg2;
            } else if (dg2 > mid) {
                mid = dg2;
            }
            int cov_out = 40064 - 128 * hi; /* 外八角 apothem 156 */
            if (cov_out <= 0) {
                continue;
            }
            if (cov_out > 256) {
                cov_out = 256;
            }
            int s_in2 = hi - 250; /* 内盘 apothem 125 */
            if (s_in2 >= 0) {
                int face;
                if (ax2 >= ay2 && ax2 >= dg2) {
                    face = dx2 >= 0 ? 0 : 2;
                } else if (ay2 >= dg2) {
                    face = dy2 >= 0 ? 1 : 3;
                } else {
                    face = (dx2 >= 0) ? ((dy2 >= 0) ? 4 : 7) : ((dy2 >= 0) ? 5 : 6);
                }
                uint16_t c = s_oak_face[face];
                int k256 = 215 + ((s_in2 * 53) >> 6); /* 径向 0.84→1.04 */
                if (hi - mid <= 4) {
                    k256 = (k256 * 179) >> 8; /* 切面交界暗槽 */
                }
                c = mul565(c, k256);
                if (s_in2 > 12 && s_in2 < 18) {
                    c = add565(c, 10, 10, 10); /* 内圈倒角高光 */
                } else if (s_in2 <= 12) {
                    c = mul565(c, 141 + 14 * s_in2); /* 内缘阴影 0.55→1.0 */
                }
                if (hi >= 307) {
                    int hv = s_oak_hl[face]; /* 外缘倒角高光 */
                    c = add565(c, hv, hv, hv);
                }
                bl_px(&row[x], c, cov_out);
                if (s_in2 > 0) {
                    continue;
                }
            }
            /* 盘面（s_in2 <= 0）：炭黑径向渐变 + 5 px 细横纹 */
            int r4 = dx2 * dx2 + dy2 * dy2;
            uint16_t c = s_rlut[r4 >> 6];
            c = mul565(c, krow);
            int covd = 128 - 128 * s_in2;
            bl_px(&row[x], c, (cov_out * covd) >> 8);
            /* 内唇暗线：|s_in + 1| < 1.6 px（2px 单位） */
            int lx = s_in2 + 2;
            int lip = 3 - (lx >= 0 ? lx : -lx);
            if (lip > 0) {
                bl_px(&row[x], rgb565(4, 6, 8), lip * 72);
            }
        }
    }
    /* 表圈四角螺丝（斜角方向 r=140.5，位于表圈中线） */
    for (int k = 0; k < 4; k++) {
        pt_t sc = polar(45.0f + (float)k * 90.0f, 140.5f);
        fill_disc(bg, sc.x, sc.y, 7.0f, rgb565(18, 21, 24), 256);
        fill_disc(bg, sc.x + 0.5f, sc.y + 0.5f, 5.6f, rgb565(70, 76, 82), 256);
        fill_disc(bg, sc.x, sc.y, 4.6f, rgb565(98, 108, 88), 256);
        capsule(bg, sc.x - 2.8f, sc.y - 2.8f, sc.x + 2.8f, sc.y + 2.8f, 0.8f, 0.8f, rgb565(26, 29, 32), 256);
        capsule(bg, sc.x - 2.8f, sc.y + 2.8f, sc.x + 2.8f, sc.y - 2.8f, 0.8f, 0.8f, rgb565(26, 29, 32), 256);
    }
    /* 粗白夜光时标：12 点双条、其余单条（3 点让位 LCD） */
    const uint16_t white = rgb565(234, 239, 241), lume = rgb565(206, 228, 246);
    for (int h = 1; h < 12; h++) {
        if (h == 3) {
            continue;
        }
        float ang = (float)h * 30.0f;
        pt_t a = polar(ang, 89.0f), b = polar(ang, 119.0f);
        capsule(bg, a.x, a.y, b.x, b.y, 4.8f, 4.8f, white, 256);
        capsule(bg, a.x, a.y, b.x, b.y, 2.64f, 2.64f, lume, 256);
    }
    bake_bar_marker(bg, 0.0f, 89.0f, 119.0f, 6.6f, 3.7f, white, lume);
    /* 3 点 LCD 日期窗（中心 272,180；46x28 圆角矩形） */
    const int ccx = 272, ccy = 180;
    for (int y = ccy - 15; y <= ccy + 15; y++) {
        int ay8 = 8 * y + 4 - 1440;
        if (ay8 < 0) {
            ay8 = -ay8;
        }
        uint16_t *row = &bg[(size_t)y * CF_W];
        for (int x = ccx - 24; x <= ccx + 24; x++) {
            int ax8 = 8 * x + 4 - 8 * ccx;
            if (ax8 < 0) {
                ax8 = -ax8;
            }
            int so = rrect_wh_s8(ax8, ay8, 184, 112, 29); /* 23x14 cr 3.6 */
            int cov = 128 - 32 * so;
            if (cov <= 0) {
                continue;
            }
            if (cov > 256) {
                cov = 256;
            }
            int si = rrect_wh_s8(ax8, ay8, 162, 90, 18); /* 20.25x11.25 cr 2.25 */
            if (si < -2) {
                int t256 = (y - 168) * 256 / 23;
                if (t256 < 0) {
                    t256 = 0;
                } else if (t256 > 256) {
                    t256 = 256;
                }
                bl_px(&row[x], mix565(rgb565(150, 162, 150), rgb565(184, 194, 182), t256), cov);
            } else {
                bl_px(&row[x], rgb565(52, 58, 62), cov);
            }
        }
    }
    draw_day_digits(bg, 272.0f, 180.0f, mday, valid, rgb565(18, 24, 20));
}

/* ---------------- MR-G 月山（卡西欧 MRG-G2000GA-1ADR 复刻） ----------------
 * 布局与 tools/clock_face_preview.py 的 bake_mrg() 同一套坐标（360 屏，圆心 180,180）：
 *  - 深紫钛壳外圈（外径 171）；深枪灰八边形托架（apothem 158.5）；拉丝八边形表圈（apothem 153.5）；
 *    抛光锥形内缘 126..133.5；水晶边 126；rehaut 115..126；盘面 r≤115；
 *  - 4 颗十字螺丝（±32° / ±148°，r=145.5）、G-SHOCK / MR-G 弧字刻字；
 *  - 12 点 24h 小盘、8 点世界时间盘（星期/LMH 红环 + 经纬网地球）、6 点世界时间 12h 小盘；
 *  - 3 点红框 LCD（星期 + NYC/CHI）、4 点菱形日期窗、红框夜光时标、红字 MR-G / CASIO；
 *  - 矢量描边字库（sf_*）替代点阵字；动态指针：分面银色剑针 + 白夜光芯 + 红秒针 + 小盘针。
 */
#define MRG_CASE 170.8f
#define MRG_A 153.5f
#define MRG_GUN 158.5f
#define MRG_CRY 126.0f
#define MRG_DIAL 115.0f
#define MRG_BEV 133.5f
#define MRG_P24X 180.0f
#define MRG_P24Y 124.0f
#define MRG_PWTX 110.0f
#define MRG_PWTY 192.0f
#define MRG_P6X 183.0f
#define MRG_P6Y 251.0f
#define MRG_LCDX 272.0f
#define MRG_LCDY 180.0f
#define MRG_DATE_X 252.0f
#define MRG_DATE_Y 225.0f

static inline float mrg_cos(float a)
{
    return fast_sin(a + 1.5707963f);
}

static inline uint16_t mixf(uint16_t a, uint16_t b, float t)
{
    if (t <= 0.0f) {
        return a;
    }
    if (t >= 1.0f) {
        return b;
    }
    return mix565(a, b, (int)(t * 256.0f + 0.5f));
}

static inline uint16_t mulf(uint16_t c, float k)
{
    return mul565(c, (int)(k * 256.0f + 0.5f));
}

/* 矢量描边字库（与 tools/clock_face_preview.py GLYPHS 同源；坐标按字高 7 归一化，y 向上） */
typedef struct { float x, y; } sf_pt_t;
typedef struct { uint16_t p0; uint8_t n; } sf_poly_t;
typedef struct { char ch; float w; uint16_t poly0; uint8_t npoly; } sf_glyph_t;
static const sf_pt_t k_sf_pts[] = {
    {0.0000f, 0.0000f}, {0.0000f, 0.6143f}, {0.2857f, 1.0000f}, {0.5714f, 0.6143f},
    {0.5714f, 0.0000f}, {0.0786f, 0.3357f}, {0.4929f, 0.3357f}, {0.0000f, 0.0000f},
    {0.0000f, 1.0000f}, {0.0000f, 1.0000f}, {0.3214f, 1.0000f}, {0.4464f, 0.9684f},
    {0.5379f, 0.8821f}, {0.5714f, 0.7643f}, {0.5379f, 0.6464f}, {0.4464f, 0.5602f},
    {0.3214f, 0.5286f}, {0.0000f, 0.5286f}, {0.0000f, 0.5286f}, {0.3500f, 0.5286f},
    {0.4750f, 0.4932f}, {0.5665f, 0.3964f}, {0.6000f, 0.2643f}, {0.5665f, 0.1321f},
    {0.4750f, 0.0354f}, {0.3500f, 0.0000f}, {0.0000f, 0.0000f}, {0.5150f, 0.8716f},
    {0.4169f, 0.9698f}, {0.3038f, 0.9997f}, {0.1923f, 0.9568f}, {0.0985f, 0.8473f},
    {0.0361f, 0.6873f}, {0.0143f, 0.5000f}, {0.0361f, 0.3127f}, {0.0985f, 0.1527f},
    {0.1923f, 0.0432f}, {0.3038f, 0.0003f}, {0.4169f, 0.0302f}, {0.5150f, 0.1284f},
    {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.1286f, 1.0000f}, {0.1286f, 1.0000f},
    {0.2980f, 0.9619f}, {0.4417f, 0.8536f}, {0.5377f, 0.6913f}, {0.5714f, 0.5000f},
    {0.5377f, 0.3087f}, {0.4417f, 0.1464f}, {0.2980f, 0.0381f}, {0.1286f, 0.0000f},
    {0.0000f, 0.0000f}, {0.5143f, 0.0000f}, {0.0000f, 0.0000f}, {0.0000f, 1.0000f},
    {0.5143f, 1.0000f}, {0.0000f, 0.5143f}, {0.4000f, 0.5143f}, {0.5143f, 1.0000f},
    {0.0000f, 1.0000f}, {0.0000f, 0.0000f}, {0.0000f, 0.5143f}, {0.4000f, 0.5143f},
    {0.4732f, 0.8940f}, {0.3587f, 0.9872f}, {0.2320f, 0.9891f}, {0.1166f, 0.8993f},
    {0.0343f, 0.7347f}, {0.0004f, 0.5262f}, {0.0213f, 0.3127f}, {0.0931f, 0.1343f},
    {0.2024f, 0.0245f}, {0.3285f, 0.0037f}, {0.4480f, 0.0760f}, {0.5385f, 0.2277f},
    {0.5829f, 0.4304f}, {0.5786f, 0.4286f}, {0.3429f, 0.4286f}, {0.0000f, 0.0000f},
    {0.0000f, 1.0000f}, {0.5714f, 0.0000f}, {0.5714f, 1.0000f}, {0.0000f, 0.5143f},
    {0.5714f, 0.5143f}, {0.0571f, 0.0000f}, {0.0571f, 1.0000f}, {0.4571f, 1.0000f},
    {0.4571f, 0.2429f}, {0.4571f, 0.2429f}, {0.4265f, 0.1214f}, {0.3429f, 0.0325f},
    {0.2286f, 0.0000f}, {0.1143f, 0.0325f}, {0.0306f, 0.1214f}, {0.0000f, 0.2429f},
    {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.5714f, 1.0000f}, {0.0000f, 0.4286f},
    {0.2143f, 0.6000f}, {0.5714f, 0.0000f}, {0.0000f, 1.0000f}, {0.0000f, 0.0000f},
    {0.4857f, 0.0000f}, {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.3571f, 0.2857f},
    {0.7143f, 1.0000f}, {0.7143f, 0.0000f}, {0.0000f, 0.0000f}, {0.0000f, 1.0000f},
    {0.5714f, 0.0000f}, {0.5714f, 1.0000f}, {0.5714f, 0.5000f}, {0.5497f, 0.6913f},
    {0.4877f, 0.8536f}, {0.3951f, 0.9619f}, {0.2857f, 1.0000f}, {0.1764f, 0.9619f},
    {0.0837f, 0.8536f}, {0.0217f, 0.6913f}, {0.0000f, 0.5000f}, {0.0217f, 0.3087f},
    {0.0837f, 0.1464f}, {0.1764f, 0.0381f}, {0.2857f, 0.0000f}, {0.3951f, 0.0381f},
    {0.4877f, 0.1464f}, {0.5497f, 0.3087f}, {0.5714f, 0.5000f}, {0.0000f, 0.0000f},
    {0.0000f, 1.0000f}, {0.0000f, 1.0000f}, {0.2929f, 1.0000f}, {0.4393f, 0.9646f},
    {0.5465f, 0.8679f}, {0.5857f, 0.7357f}, {0.5465f, 0.6036f}, {0.4393f, 0.5068f},
    {0.2929f, 0.4714f}, {0.0000f, 0.4714f}, {0.5714f, 0.5000f}, {0.5497f, 0.6913f},
    {0.4877f, 0.8536f}, {0.3951f, 0.9619f}, {0.2857f, 1.0000f}, {0.1764f, 0.9619f},
    {0.0837f, 0.8536f}, {0.0217f, 0.6913f}, {0.0000f, 0.5000f}, {0.0217f, 0.3087f},
    {0.0837f, 0.1464f}, {0.1764f, 0.0381f}, {0.2857f, 0.0000f}, {0.3951f, 0.0381f},
    {0.4877f, 0.1464f}, {0.5497f, 0.3087f}, {0.5714f, 0.5000f}, {0.3571f, 0.2143f},
    {0.6000f, -0.0286f}, {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.0000f, 1.0000f},
    {0.2929f, 1.0000f}, {0.4393f, 0.9646f}, {0.5465f, 0.8679f}, {0.5857f, 0.7357f},
    {0.5465f, 0.6036f}, {0.4393f, 0.5068f}, {0.2929f, 0.4714f}, {0.0000f, 0.4714f},
    {0.2857f, 0.4714f}, {0.5786f, 0.0000f}, {0.5270f, 0.8786f}, {0.4354f, 0.9620f},
    {0.3100f, 0.9991f}, {0.1791f, 0.9815f}, {0.0723f, 0.9132f}, {0.0137f, 0.8097f},
    {0.0166f, 0.6943f}, {0.0803f, 0.5931f}, {0.1904f, 0.5289f}, {0.1880f, 0.5265f},
    {0.0553f, 0.4319f}, {0.0003f, 0.2833f}, {0.0415f, 0.1306f}, {0.1650f, 0.0254f},
    {0.3292f, 0.0032f}, {0.4787f, 0.0713f}, {0.5632f, 0.2069f}, {0.5542f, 0.3643f},
    {0.0000f, 1.0000f}, {0.5714f, 1.0000f}, {0.2857f, 1.0000f}, {0.2857f, 0.0000f},
    {0.0000f, 1.0000f}, {0.0000f, 0.2714f}, {0.0000f, 0.2714f}, {0.0217f, 0.1676f},
    {0.0837f, 0.0795f}, {0.1764f, 0.0207f}, {0.2857f, 0.0000f}, {0.3951f, 0.0207f},
    {0.4877f, 0.0795f}, {0.5497f, 0.1676f}, {0.5714f, 0.2714f}, {0.5714f, 1.0000f},
    {0.0000f, 1.0000f}, {0.2857f, 0.0000f}, {0.5714f, 1.0000f}, {0.0000f, 1.0000f},
    {0.1500f, 0.0000f}, {0.3571f, 0.6571f}, {0.5643f, 0.0000f}, {0.7143f, 1.0000f},
    {0.0000f, 0.0000f}, {0.5714f, 1.0000f}, {0.0000f, 1.0000f}, {0.5714f, 0.0000f},
    {0.0000f, 1.0000f}, {0.2857f, 0.4714f}, {0.5714f, 1.0000f}, {0.2857f, 0.4714f},
    {0.2857f, 0.4714f}, {0.2857f, 0.0000f}, {0.0000f, 1.0000f}, {0.5714f, 1.0000f},
    {0.0000f, 0.0000f}, {0.5714f, 0.0000f}, {0.5714f, 0.5000f}, {0.5497f, 0.6913f},
    {0.4877f, 0.8536f}, {0.3951f, 0.9619f}, {0.2857f, 1.0000f}, {0.1764f, 0.9619f},
    {0.0837f, 0.8536f}, {0.0217f, 0.6913f}, {0.0000f, 0.5000f}, {0.0217f, 0.3087f},
    {0.0837f, 0.1464f}, {0.1764f, 0.0381f}, {0.2857f, 0.0000f}, {0.3951f, 0.0381f},
    {0.4877f, 0.1464f}, {0.5497f, 0.3087f}, {0.5714f, 0.5000f}, {0.0857f, 0.7857f},
    {0.2857f, 1.0000f}, {0.2857f, 0.0000f}, {0.0714f, 0.0000f}, {0.4714f, 0.0000f},
    {0.0097f, 0.8094f}, {0.0502f, 0.8885f}, {0.1178f, 0.9509f}, {0.2046f, 0.9894f},
    {0.3007f, 0.9996f}, {0.3951f, 0.9804f}, {0.4769f, 0.9340f}, {0.5368f, 0.8656f},
    {0.5679f, 0.7831f}, {0.5666f, 0.6960f}, {0.5332f, 0.6143f}, {0.0000f, 0.0000f},
    {0.5714f, 0.0000f}, {0.0445f, 0.8786f}, {0.1386f, 0.9634f}, {0.2675f, 0.9995f},
    {0.4007f, 0.9784f}, {0.5067f, 0.9050f}, {0.5606f, 0.7967f}, {0.5495f, 0.6791f},
    {0.4761f, 0.5799f}, {0.3578f, 0.5226f}, {0.3106f, 0.5418f}, {0.4470f, 0.4955f},
    {0.5420f, 0.3915f}, {0.5710f, 0.2566f}, {0.5267f, 0.1256f}, {0.4204f, 0.0320f},
    {0.2795f, 0.0001f}, {0.1402f, 0.0379f}, {0.0383f, 0.1357f}, {0.4429f, 0.0000f},
    {0.4429f, 1.0000f}, {0.0000f, 0.3429f}, {0.5714f, 0.3429f}, {0.5286f, 1.0000f},
    {0.0643f, 1.0000f}, {0.0357f, 0.6143f}, {0.1429f, 0.6357f}, {0.1429f, 0.6131f},
    {0.2829f, 0.6571f}, {0.4237f, 0.6163f}, {0.5289f, 0.5011f}, {0.5712f, 0.3413f},
    {0.5398f, 0.1783f}, {0.4427f, 0.0541f}, {0.3051f, 0.0008f}, {0.1625f, 0.0321f},
    {0.0517f, 0.1401f}, {0.5714f, 0.3143f}, {0.5431f, 0.4506f}, {0.4639f, 0.5600f},
    {0.3493f, 0.6207f}, {0.2221f, 0.6207f}, {0.1076f, 0.5600f}, {0.0283f, 0.4506f},
    {0.0000f, 0.3143f}, {0.0283f, 0.1779f}, {0.1076f, 0.0686f}, {0.2221f, 0.0079f},
    {0.3493f, 0.0079f}, {0.4639f, 0.0686f}, {0.5431f, 0.1779f}, {0.5714f, 0.3143f},
    {0.0214f, 0.4857f}, {0.0225f, 0.6547f}, {0.0362f, 0.7250f}, {0.0651f, 0.7898f},
    {0.1074f, 0.8453f}, {0.1607f, 0.8884f}, {0.2220f, 0.9166f}, {0.2878f, 0.9283f},
    {0.3543f, 0.9228f}, {0.4177f, 0.9005f}, {0.0000f, 1.0000f}, {0.5714f, 1.0000f},
    {0.2286f, 0.0000f}, {0.5500f, 0.7500f}, {0.5238f, 0.8585f}, {0.4505f, 0.9455f},
    {0.3445f, 0.9937f}, {0.2269f, 0.9937f}, {0.1209f, 0.9455f}, {0.0476f, 0.8585f},
    {0.0214f, 0.7500f}, {0.0476f, 0.6415f}, {0.1209f, 0.5545f}, {0.2269f, 0.5063f},
    {0.3445f, 0.5063f}, {0.4505f, 0.5545f}, {0.5238f, 0.6415f}, {0.5500f, 0.7500f},
    {0.5786f, 0.2643f}, {0.5496f, 0.3790f}, {0.4683f, 0.4709f}, {0.3509f, 0.5219f},
    {0.2205f, 0.5219f}, {0.1031f, 0.4709f}, {0.0219f, 0.3790f}, {-0.0071f, 0.2643f},
    {0.0219f, 0.1496f}, {0.1031f, 0.0577f}, {0.2205f, 0.0066f}, {0.3509f, 0.0066f},
    {0.4683f, 0.0577f}, {0.5496f, 0.1496f}, {0.5786f, 0.2643f}, {0.5714f, 0.6857f},
    {0.5431f, 0.8221f}, {0.4639f, 0.9314f}, {0.3493f, 0.9921f}, {0.2221f, 0.9921f},
    {0.1076f, 0.9314f}, {0.0283f, 0.8221f}, {0.0000f, 0.6857f}, {0.0283f, 0.5494f},
    {0.1076f, 0.4400f}, {0.2221f, 0.3793f}, {0.3493f, 0.3793f}, {0.4639f, 0.4400f},
    {0.5431f, 0.5494f}, {0.5714f, 0.6857f}, {0.5571f, 0.4857f}, {0.5601f, 0.4235f},
    {0.5617f, 0.3304f}, {0.5367f, 0.2413f}, {0.4875f, 0.1647f}, {0.4189f, 0.1080f},
    {0.3375f, 0.0767f}, {0.2511f, 0.0738f}, {0.1680f, 0.0995f}, {0.0000f, 0.5143f},
    {0.3429f, 0.5143f}, {0.0500f, 0.0500f}, {0.0500f, 0.0500f},
};
static const sf_poly_t k_sf_polys[] = {
    {0, 5}, {5, 2}, {7, 2}, {9, 9}, {18, 9}, {27, 13},
    {40, 13}, {53, 4}, {57, 2}, {59, 3}, {62, 2}, {64, 15},
    {79, 2}, {81, 2}, {83, 2}, {85, 2}, {87, 9}, {96, 2},
    {98, 2}, {100, 2}, {102, 3}, {105, 5}, {110, 4}, {114, 17},
    {131, 2}, {133, 9}, {142, 17}, {159, 2}, {161, 2}, {163, 9},
    {172, 2}, {174, 18}, {192, 2}, {194, 2}, {196, 12}, {208, 3},
    {211, 5}, {216, 2}, {218, 2}, {220, 2}, {222, 2}, {224, 2},
    {226, 4}, {230, 17}, {247, 3}, {250, 2}, {252, 13}, {265, 18},
    {283, 4}, {287, 14}, {301, 15}, {316, 10}, {326, 3}, {329, 15},
    {344, 15}, {359, 15}, {374, 9}, {383, 2}, {385, 2},
};
static const sf_glyph_t k_sf_glyphs[] = {
    {'A', 0.5714f, 0, 2},
    {'B', 0.5714f, 2, 3},
    {'C', 0.5714f, 5, 1},
    {'D', 0.5714f, 6, 1},
    {'E', 0.5143f, 7, 2},
    {'F', 0.5143f, 9, 2},
    {'G', 0.5786f, 11, 1},
    {'H', 0.5714f, 12, 3},
    {'I', 0.1143f, 15, 1},
    {'J', 0.4571f, 16, 1},
    {'K', 0.5714f, 17, 3},
    {'L', 0.4857f, 20, 1},
    {'M', 0.7143f, 21, 1},
    {'N', 0.5714f, 22, 1},
    {'O', 0.5714f, 23, 1},
    {'P', 0.5714f, 24, 2},
    {'Q', 0.5857f, 26, 2},
    {'R', 0.5714f, 28, 3},
    {'S', 0.5714f, 31, 1},
    {'T', 0.5714f, 32, 2},
    {'U', 0.5714f, 34, 1},
    {'V', 0.5714f, 35, 1},
    {'W', 0.7143f, 36, 1},
    {'X', 0.5714f, 37, 2},
    {'Y', 0.5714f, 39, 3},
    {'Z', 0.5714f, 42, 1},
    {'0', 0.5714f, 43, 1},
    {'1', 0.4857f, 44, 2},
    {'2', 0.5714f, 46, 1},
    {'3', 0.5714f, 47, 1},
    {'4', 0.5714f, 48, 1},
    {'5', 0.5714f, 49, 1},
    {'6', 0.5714f, 50, 2},
    {'7', 0.5714f, 52, 1},
    {'8', 0.5714f, 53, 2},
    {'9', 0.5714f, 55, 2},
    {'-', 0.3429f, 57, 1},
    {'.', 0.1000f, 58, 1},
    {' ', 0.3429f, 59, 0},
};
#define SF_NGLYPHS 39

static const sf_glyph_t *sf_find(char ch)
{
    for (int i = 0; i < SF_NGLYPHS; i++) {
        if (k_sf_glyphs[i].ch == ch) {
            return &k_sf_glyphs[i];
        }
    }
    return &k_sf_glyphs[SF_NGLYPHS - 3]; /* '-' fallback */
}

/* 矢量描边文字：cap 字高 px，r 笔画半宽 px；mode bit0 阴影 / bit1 高光。
 * 整段文字先收集线段，再按像素取全部线段的最小 SDF 做一次混合：消除逐段胶囊在笔画接头处
 * 重复混色造成的鼓包/颗粒，笔画更平滑、边缘更干净。 */
typedef struct {
    float ax, ay, bx, by, r;
    float minx, miny, maxx, maxy;
} sf_seg_t;
#define SF_MAX_SEGS 640
static sf_seg_t k_sf_segs[SF_MAX_SEGS];

static void sf_seg_add(int *n, float x0, float y0, float x1, float y1, float r)
{
    if (*n >= SF_MAX_SEGS) {
        return;
    }
    sf_seg_t *s = &k_sf_segs[(*n)++];
    s->ax = x0;
    s->ay = y0;
    s->bx = x1;
    s->by = y1;
    s->r = r;
    s->minx = (x0 < x1 ? x0 : x1) - r;
    s->maxx = (x0 > x1 ? x0 : x1) + r;
    s->miny = (y0 < y1 ? y0 : y1) - r;
    s->maxy = (y0 > y1 ? y0 : y1) + r;
}

static void sf_raster(uint16_t *buf, const sf_seg_t *segs, int n, uint16_t col, int a)
{
    if (n <= 0) {
        return;
    }
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, rmax = 0.0f;
    for (int i = 0; i < n; i++) {
        const sf_seg_t *s = &segs[i];
        if (s->minx < x0) {
            x0 = s->minx;
        }
        if (s->miny < y0) {
            y0 = s->miny;
        }
        if (s->maxx > x1) {
            x1 = s->maxx;
        }
        if (s->maxy > y1) {
            y1 = s->maxy;
        }
        if (s->r > rmax) {
            rmax = s->r;
        }
    }
    int xi0 = (int)(x0 - 1.0f), xi1 = (int)(x1 + 1.0f) + 1;
    int yi0 = (int)(y0 - 1.0f), yi1 = (int)(y1 + 1.0f) + 1;
    if (xi0 < 0) {
        xi0 = 0;
    }
    if (yi0 < 0) {
        yi0 = 0;
    }
    if (xi1 > CF_W - 1) {
        xi1 = CF_W - 1;
    }
    if (yi1 > CF_H - 1) {
        yi1 = CF_H - 1;
    }
    for (int y = yi0; y <= yi1; y++) {
        float py = (float)y + 0.5f;
        uint16_t *row = &buf[(size_t)y * CF_W];
        for (int x = xi0; x <= xi1; x++) {
            float px = (float)x + 0.5f;
            float sd = 1e9f;
            for (int i = 0; i < n; i++) {
                const sf_seg_t *s = &segs[i];
                float ox = px < s->minx ? s->minx - px : (px > s->maxx ? px - s->maxx : 0.0f);
                if (ox >= sd) {
                    continue;
                }
                float oy = py < s->miny ? s->miny - py : (py > s->maxy ? py - s->maxy : 0.0f);
                if (oy >= sd) {
                    continue;
                }
                float ex = s->bx - s->ax, ey = s->by - s->ay;
                float l2 = ex * ex + ey * ey;
                float qx, qy;
                if (l2 > 1e-9f) {
                    float t = ((px - s->ax) * ex + (py - s->ay) * ey) * fast_rcp(l2);
                    if (t < 0.0f) {
                        t = 0.0f;
                    } else if (t > 1.0f) {
                        t = 1.0f;
                    }
                    qx = px - s->ax - ex * t;
                    qy = py - s->ay - ey * t;
                } else {
                    qx = px - s->ax;
                    qy = py - s->ay;
                }
                float d = fast_sqrt(qx * qx + qy * qy) - s->r;
                if (d < sd) {
                    sd = d;
                }
            }
            if (sd < 0.5f) {
                float cov = 0.5f - sd;
                if (cov > 1.0f) {
                    cov = 1.0f;
                }
                int al = (int)(cov * 256.0f + 0.5f);
                bl_px(&row[x], col, (al * a) >> 8);
            }
        }
    }
}

static void sf_text(uint16_t *buf, float cx, float cy, const char *s, float cap, float r, uint16_t col, float gap,
                    int mode, uint16_t shcol, uint16_t hicol)
{
    int n = (int)strlen(s);
    if (n <= 0) {
        return;
    }
    float total = gap * (float)(n - 1);
    for (int i = 0; i < n; i++) {
        total += sf_find(s[i])->w * cap;
    }
    int npass = 1 + ((mode & 1) ? 1 : 0) + ((mode & 2) ? 1 : 0);
    for (int pass = 0; pass < npass; pass++) {
        uint16_t pc;
        float ox, oy;
        if ((mode & 1) && pass == 0) {
            pc = shcol;
            float sh = 0.72f * (r > 0.55f ? r : 0.55f);
            ox = oy = sh;
        } else if ((mode & 2) && pass == ((mode & 1) ? 1 : 0)) {
            pc = hicol;
            ox = oy = -0.5f;
        } else {
            pc = col;
            ox = oy = 0.0f;
        }
        int ns = 0;
        float x = cx - total * 0.5f;
        for (int i = 0; i < n; i++) {
            const sf_glyph_t *g = sf_find(s[i]);
            for (int pi = 0; pi < g->npoly; pi++) {
                const sf_poly_t *pl = &k_sf_polys[g->poly0 + pi];
                float px0 = 0.0f, py0 = 0.0f;
                for (int k = 0; k < pl->n; k++) {
                    const sf_pt_t *pt = &k_sf_pts[pl->p0 + k];
                    float wx = x + pt->x * cap + ox;
                    float wy = cy + (0.5f - pt->y) * cap + oy;
                    if (k > 0) {
                        sf_seg_add(&ns, px0, py0, wx, wy, r);
                    }
                    px0 = wx;
                    py0 = wy;
                }
                if (pl->n == 1) {
                    sf_seg_add(&ns, px0, py0, px0, py0, r);
                }
            }
            x += g->w * cap + gap;
        }
        sf_raster(buf, k_sf_segs, ns, pc, 256);
    }
}

/* 环形文字：bottom=true 时字头朝圆心（下弧正向可读） */
static void sf_arc(uint16_t *buf, const char *s, float ang_c, float rr, float cap, float r, uint16_t col, float gap,
                   bool bottom, float ocx, float ocy, int mode, uint16_t shcol, uint16_t hicol)
{
    int n = (int)strlen(s);
    if (n <= 0) {
        return;
    }
    float ws[16];
    float total = gap * (float)(n - 1);
    if (n > 16) {
        n = 16;
    }
    for (int i = 0; i < n; i++) {
        ws[i] = sf_find(s[i])->w * cap;
        total += ws[i];
    }
    float ang = ang_c * (CF_PI / 180.0f);
    int npass = 1 + ((mode & 1) ? 1 : 0) + ((mode & 2) ? 1 : 0);
    for (int pass = 0; pass < npass; pass++) {
        uint16_t pc;
        float ox, oy;
        if ((mode & 1) && pass == 0) {
            pc = shcol;
            float sh = 0.72f * (r > 0.55f ? r : 0.55f);
            ox = oy = sh;
        } else if ((mode & 2) && pass == ((mode & 1) ? 1 : 0)) {
            pc = hicol;
            ox = oy = -0.5f;
        } else {
            pc = col;
            ox = oy = 0.0f;
        }
        int ns = 0;
        float acc = 0.0f;
        for (int i = 0; i < n; i++) {
            const sf_glyph_t *g = sf_find(s[i]);
            float off = acc + ws[i] * 0.5f - total * 0.5f;
            float phi = bottom ? (ang - off * fast_rcp(rr)) : (ang + off * fast_rcp(rr));
            float rx = fast_sin(phi), ry = -mrg_cos(phi);
            float px = ocx + rx * rr, py = ocy + ry * rr;
            float ux, uy, vx, vy;
            if (bottom) {
                ux = -mrg_cos(phi);
                uy = -fast_sin(phi);
                vx = -rx;
                vy = -ry;
            } else {
                ux = mrg_cos(phi);
                uy = fast_sin(phi);
                vx = rx;
                vy = ry;
            }
            for (int pi = 0; pi < g->npoly; pi++) {
                const sf_poly_t *pl = &k_sf_polys[g->poly0 + pi];
                float qx0 = 0.0f, qy0 = 0.0f;
                for (int k = 0; k < pl->n; k++) {
                    const sf_pt_t *pt = &k_sf_pts[pl->p0 + k];
                    float lu = (pt->x - g->w * 0.5f) * cap;
                    float lv = (pt->y - 0.5f) * cap;
                    float wx = px + ux * lu + vx * lv + ox;
                    float wy = py + uy * lu + vy * lv + oy;
                    if (k > 0) {
                        sf_seg_add(&ns, qx0, qy0, wx, wy, r);
                    }
                    qx0 = wx;
                    qy0 = wy;
                }
                if (pl->n == 1) {
                    sf_seg_add(&ns, qx0, qy0, qx0, qy0, r);
                }
            }
            acc += ws[i] + gap;
        }
        sf_raster(buf, k_sf_segs, ns, pc, 256);
    }
}

static const float k_oct_c[8] = {1.0f, 0.70710678f, 0.0f, -0.70710678f, -1.0f, -0.70710678f, 0.0f, 0.70710678f};
static const float k_oct_s[8] = {0.0f, 0.70710678f, 1.0f, 0.70710678f, 0.0f, -0.70710678f, -1.0f, -0.70710678f};
static const float k_oct_lit[8] = {0.1464f, 0.1464f, 0.0f, 0.5f, 0.8536f, 1.0f, 0.8536f, 0.5f};

static inline float oct_sd(float dx, float dy, float A)
{
    float sd = -1e9f;
    for (int k = 0; k < 8; k++) {
        float d = dx * k_oct_c[k] + dy * k_oct_s[k] - A;
        if (d > sd) {
            sd = d;
        }
    }
    return sd;
}

static inline int oct_facet(float dx, float dy)
{
    float best = -1e9f;
    int bi = 0;
    for (int k = 0; k < 8; k++) {
        float d = dx * k_oct_c[k] + dy * k_oct_s[k];
        if (d > best) {
            best = d;
            bi = k;
        }
    }
    return bi;
}

static uint16_t mrg_purple_col(float dx, float dy, float d)
{
    float t = clampf(0.5f + (dx * 0.55f + dy * 0.83f) / 342.0f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(130, 68, 150), rgb565(32, 15, 42), t);
    float m = fast_sin(dx * 0.60f + dy * 0.28f) * fast_sin(dx * 0.24f - dy * 0.83f);
    c = mulf(c, 0.90f + 0.17f * m + 0.035f * fast_sin(dx * 1.7f + dy * 0.9f));
    float lt = clampf((-dx * 0.6f - dy * 0.8f) / 242.0f, 0.0f, 1.0f);
    c = add565(c, (int)(26.0f * lt * lt), (int)(20.0f * lt * lt), (int)(26.0f * lt * lt));
    if (d > 166.0f) {
        c = mulf(c, 0.55f + 0.45f * clampf(1.0f - (d - 166.0f) / 5.5f, 0.0f, 1.0f));
    }
    return c;
}

static uint16_t mrg_gun_col(float dx, float dy, float sd, int facet)
{
    float lit = k_oct_lit[facet];
    float t = clampf(0.5f + (dx * 0.55f + dy * 0.83f) / 342.0f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(92, 96, 104), rgb565(26, 28, 34), t);
    c = mulf(c, 0.84f + 0.32f * lit);
    if (sd > -1.6f) {
        c = mixf(c, rgb565(128, 132, 140), clampf(1.0f + sd / 1.6f, 0.0f, 1.0f) * 0.65f);
    } else if (sd < -4.4f) {
        c = mulf(c, 0.55f);
    }
    return c;
}

static uint16_t mrg_bezel_col(float dx, float dy, float d, float sd, int facet)
{
    if (d < MRG_BEV) {
        float t = clampf((d - MRG_CRY) / (MRG_BEV - MRG_CRY), 0.0f, 1.0f);
        float th = fast_atan2(dy, dx) + 2.35619449f; /* +135 deg */
        float la = mrg_cos(th);
        float k = clampf(0.5f + 0.5f * la, 0.0f, 1.0f);
        uint16_t c = mixf(rgb565(86, 92, 104), rgb565(238, 241, 245), k);
        c = mulf(c, 0.82f + 0.26f * fast_sin(CF_PI * t) + 0.08f * t);
        if (d < MRG_CRY + 0.9f) {
            return rgb565(34, 36, 42);
        }
        if (t > 0.90f) {
            return rgb565(46, 48, 56);
        }
        return c;
    }
    float t = clampf(0.5f + (dx * 0.55f + dy * 0.83f) / 342.0f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(156, 160, 166), rgb565(56, 60, 67), t);
    float lit = k_oct_lit[facet];
    c = mulf(c, 0.80f + 0.34f * lit);
    float faa = (float)facet * 0.78539816f;
    float along = -dx * k_oct_s[facet] + dy * k_oct_c[facet];
    float br = fast_sin(along * 2.3f + faa * 3.0f) * 0.60f + fast_sin(along * 5.1f + d * 0.12f) * 0.40f;
    c = mulf(c, 1.0f + 0.042f * br);
    float hl = clampf((-dx - dy) / 241.0f, 0.0f, 1.0f);
    c = add565(c, (int)(48.0f * hl * hl), (int)(50.0f * hl * hl), (int)(52.0f * hl * hl));
    if (sd > -2.6f) {
        float e = clampf((sd + 2.6f) / 2.6f, 0.0f, 1.0f);
        if (lit > 0.55f) {
            c = mixf(c, rgb565(206, 210, 214), e * 0.80f);
        } else {
            c = mixf(c, rgb565(28, 30, 36), e * 0.75f);
        }
    }
    if (sd > -0.55f) {
        return rgb565(30, 32, 38);
    }
    return c;
}

static uint16_t mrg_rehaut_col(float dx, float dy, float d)
{
    float t = (d - MRG_DIAL) / (MRG_CRY - MRG_DIAL);
    float lt = clampf(0.5f - (dx * 0.5f + dy * 0.8f) / 150.0f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(12, 14, 20), rgb565(58, 64, 82), lt * (0.35f + 0.65f * t));
    if (d > MRG_CRY - 1.8f) {
        c = mixf(c, rgb565(150, 156, 168), clampf((d - (MRG_CRY - 1.8f)) / 1.4f, 0.0f, 1.0f) * 0.55f);
    }
    if (d < MRG_DIAL + 1.4f) {
        c = mulf(c, 0.42f);
    }
    return c;
}

static uint16_t mrg_dial_col(float dx, float dy, float d)
{
    float lt = clampf(0.5f - (dx * 0.55f + dy * 0.80f) / 115.0f * 0.58f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(14, 18, 34), rgb565(68, 80, 116), lt * 0.97f);
    float g = fast_sin(dx * 2.65f + 0.7f * fast_sin(dy * 0.12f)) * 0.5f + 0.5f;
    c = mulf(c, 0.91f + 0.14f * g);
    c = add565(c, (int)(5.0f * lt * lt), (int)(7.0f * lt * lt), (int)(12.0f * lt * lt));
    float r = clampf(1.0f - d / 115.0f, 0.0f, 1.0f);
    c = mulf(c, 1.0f + 0.16f * r * r);
    if (d > 108.5f) {
        c = mulf(c, 0.50f + 0.50f * clampf((MRG_DIAL - d) / 6.5f, 0.0f, 1.0f));
    }
    return c;
}

static uint16_t mrg_red_col(float dx, float dy, float d, float r0, float r1)
{
    float t = clampf(0.5f - (dx * 0.6f + dy * 0.8f) / (r1 * 1.05f) * 0.60f, 0.0f, 1.0f);
    float edge = clampf((d - r0) / (r1 - r0), 0.0f, 1.0f);
    float bevel = 0.76f + 0.36f * fast_sin(CF_PI * edge);
    float hl = clampf(1.0f - fabsf((dx * 0.62f + dy * 0.78f) / r1 + 0.42f) * 1.7f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(104, 10, 18), rgb565(204, 34, 42), 0.30f + 0.70f * t);
    c = mulf(c, bevel * 0.92f + 0.10f * hl);
    c = add565(c, (int)(40.0f * hl), (int)(16.0f * hl), (int)(12.0f * hl));
    return c;
}

static uint16_t mrg_gold_col(float dx, float dy)
{
    float hl = clampf(0.5f - (dx * 0.6f + dy * 0.8f), 0.0f, 1.0f);
    return mixf(rgb565(104, 82, 40), rgb565(224, 200, 126), hl);
}

static void mrg_gold_ring(uint16_t *buf, float cx, float cy, float r0, float r1)
{
    int x0 = (int)(cx - r1 - 1.5f), x1 = (int)(cx + r1 + 1.5f) + 1;
    int y0 = (int)(cy - r1 - 1.5f), y1 = (int)(cy + r1 + 1.5f) + 1;
    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= CF_H) {
            continue;
        }
        float dy = (float)y + 0.5f - cy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x >= CF_W) {
                continue;
            }
            float dx = (float)x + 0.5f - cx;
            float d = fast_sqrt(dx * dx + dy * dy);
            float cov = (d - r0 < r1 - d ? d - r0 : r1 - d) + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            int a = cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f);
            bl_px(&row[x], mrg_gold_col(dx, dy), a);
        }
    }
}

static void mrg_red_ring(uint16_t *buf, float cx, float cy, float r0, float r1)
{
    int x0 = (int)(cx - r1 - 1.5f), x1 = (int)(cx + r1 + 1.5f) + 1;
    int y0 = (int)(cy - r1 - 1.5f), y1 = (int)(cy + r1 + 1.5f) + 1;
    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= CF_H) {
            continue;
        }
        float dy = (float)y + 0.5f - cy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x >= CF_W) {
                continue;
            }
            float dx = (float)x + 0.5f - cx;
            float d = fast_sqrt(dx * dx + dy * dy);
            float cov = (d - r0 < r1 - d ? d - r0 : r1 - d) + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            int a = cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f);
            bl_px(&row[x], mrg_red_col(dx, dy, d, r0, r1), a);
        }
    }
}

/* 带方向光照渐变的小圆盘（螺丝用） */
static void mrg_sdisc(uint16_t *buf, float cx, float cy, float r, uint16_t ca, uint16_t cb, float scale)
{
    int x0 = (int)(cx - r - 1.5f), x1 = (int)(cx + r + 1.5f) + 1;
    int y0 = (int)(cy - r - 1.5f), y1 = (int)(cy + r + 1.5f) + 1;
    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= CF_H) {
            continue;
        }
        float dy = (float)y + 0.5f - cy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x >= CF_W) {
                continue;
            }
            float dx = (float)x + 0.5f - cx;
            float d = fast_sqrt(dx * dx + dy * dy);
            float cov = r - d + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            float t = clampf(0.5f - (dx * 0.5f + dy * 0.86f) / scale, 0.0f, 1.0f);
            int a = cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f);
            bl_px(&row[x], mixf(ca, cb, t), a);
        }
    }
}

static void mrg_globe(uint16_t *buf, float cx, float cy, float R)
{
    static const float lats[5] = {-0.8660254f, -0.5f, 0.0f, 0.5f, 0.8660254f};
    static const float lons[5] = {-0.8660254f, -0.5f, 0.0f, 0.5f, 0.8660254f};
    int x0 = (int)(cx - R - 1.5f), x1 = (int)(cx + R + 1.5f) + 1;
    int y0 = (int)(cy - R - 1.5f), y1 = (int)(cy + R + 1.5f) + 1;
    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= CF_H) {
            continue;
        }
        float dy = (float)y + 0.5f - cy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x >= CF_W) {
                continue;
            }
            float dx = (float)x + 0.5f - cx;
            float d = fast_sqrt(dx * dx + dy * dy);
            float cov = R - d + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            float u = dx * fast_rcp(R), v = dy * fast_rcp(R);
            float z2 = 1.0f - u * u - v * v;
            float lit = clampf(0.52f - 0.62f * (u * 0.55f + v * 0.80f) + 0.22f * fast_sqrt(z2 > 0.0f ? z2 : 0.0f),
                               0.0f, 1.0f);
            uint16_t c = mixf(rgb565(9, 14, 28), rgb565(54, 76, 104), lit);
            bool line = false;
            if (u * u + v * v < 1.02f) {
                for (int i = 0; i < 5; i++) {
                    if (fabsf(v - lats[i]) * R < 0.45f) {
                        line = true;
                        break;
                    }
                }
                if (!line) {
                    float sv = fast_sqrt(1.0f - v * v > 0.0f ? 1.0f - v * v : 0.0f);
                    float thr = 0.45f / R * (sv > 0.55f ? sv : 0.55f) * 1.25f;
                    for (int i = 0; i < 5; i++) {
                        if (fabsf(u - lons[i] * sv) < thr) {
                            line = true;
                            break;
                        }
                    }
                }
            }
            if (line) {
                c = mixf(c, rgb565(158, 172, 190), 0.72f);
            }
            float gx = u + 0.36f, gy = v + 0.30f;
            float gl = clampf(1.0f - fast_sqrt(gx * gx + gy * gy) * 2.38095f, 0.0f, 1.0f);
            c = add565(c, (int)(60.0f * gl * gl), (int)(66.0f * gl * gl), (int)(74.0f * gl * gl));
            if (d > R - 1.2f) {
                c = mulf(c, 0.45f);
            }
            int a = cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f);
            bl_px(&row[x], c, a);
        }
    }
}

static void mrg_tick(uint16_t *buf, float cx, float cy, float ang, float r0, float r1, float hw, uint16_t col, int a)
{
    pt_t p0 = polar(ang, r0), p1 = polar(ang, r1);
    capsule(buf, p0.x, p0.y, p1.x, p1.y, hw, hw, col, a);
}

static inline float mrg_rr_sd(float u, float v, float r0, float r1, float hw, float cr)
{
    float qx = fabsf(u) - (hw - cr);
    float qy = fmaxf(r0 + cr - v, v - (r1 - cr));
    return fminf(fmaxf(qx, qy), 0.0f) + fast_sqrt((qx > 0.0f ? qx * qx : 0.0f) + (qy > 0.0f ? qy * qy : 0.0f)) -
           cr;
}

/* 悬浮感立体时标：右下投影 + 金属红斜切边框（左上亮边 / 右下暗边）+ 凸起夜光芯（亮面/暗面/高光） */
static void mrg_marker(uint16_t *buf, float ang, float r0, float r1, float off)
{
    float a = ang * (CF_PI / 180.0f);
    float rax = fast_sin(a), ray = -mrg_cos(a);
    float tax = mrg_cos(a), tay = fast_sin(a);
    int nside = off > 0.0f ? 2 : 1;
    for (int si = 0; si < nside; si++) {
        float sgn = off > 0.0f ? (si == 0 ? -1.0f : 1.0f) : 0.0f;
        pt_t p0 = polar(ang, r0 - 3.0f), p1 = polar(ang, r1 + 3.0f);
        float mg = 11.0f + off;
        int x0 = (int)((p0.x < p1.x ? p0.x : p1.x) - mg), x1 = (int)((p0.x > p1.x ? p0.x : p1.x) + mg) + 1;
        int y0 = (int)((p0.y < p1.y ? p0.y : p1.y) - mg), y1 = (int)((p0.y > p1.y ? p0.y : p1.y) + mg) + 1;
        for (int y = y0; y <= y1; y++) {
            if (y < 0 || y >= CF_H) {
                continue;
            }
            uint16_t *row = &buf[(size_t)y * CF_W];
            float py = (float)y + 0.5f - CF_CY;
            for (int x = x0; x <= x1; x++) {
                if (x < 0 || x >= CF_W) {
                    continue;
                }
                float px = (float)x + 0.5f - CF_CX;
                float v = px * rax + py * ray;
                float u = px * tax + py * tay - off * sgn;
                /* 投影：屏幕右下偏移 (1.6, 2.0)，柔化 1px */
                float su = u - (1.6f * tax + 2.0f * tay);
                float sv = v - (1.6f * rax + 2.0f * ray);
                if (sv >= r0 - 2.0f && sv <= r1 + 3.0f && fabsf(su) < 10.0f) {
                    float tv_s = clampf((sv - r0) / (r1 - r0), 0.0f, 1.0f);
                    float hw_s = 5.25f + 0.50f * tv_s;
                    float sds = mrg_rr_sd(su, sv, r0, r1, hw_s, 2.3f) - 1.0f;
                    if (sds < 0.5f) {
                        float sc = clampf(0.5f - sds, 0.0f, 1.0f);
                        bl_px(&row[x], rgb565(4, 5, 9), (int)(sc * 0.46f * 256.0f + 0.5f));
                    }
                }
                if (v < r0 - 1.5f || v > r1 + 1.5f || fabsf(u) > 8.0f) {
                    continue;
                }
                float tv = clampf((v - r0) / (r1 - r0), 0.0f, 1.0f);
                float hw = 5.25f + 0.50f * tv;
                float sd = mrg_rr_sd(u, v, r0, r1, hw, 2.3f);
                if (sd > 0.5f) {
                    continue;
                }
                float cov = clampf(0.5f - sd, 0.0f, 1.0f);
                float lhw = hw - 2.35f;
                float lr0 = r0 + 2.55f, lr1 = r1 - 2.55f;
                float lsd = mrg_rr_sd(u, v, lr0, lr1, lhw, 1.25f);
                float depth = -sd;
                uint16_t c;
                if (lsd < 0.5f) {
                    if (lsd > -0.55f) {
                        c = rgb565(58, 12, 16); /* 夜光槽暗缝 */
                    } else if (lsd > -1.15f) {
                        c = rgb565(116, 132, 126); /* 夜光侧壁（背光） */
                    } else {
                        float top = clampf(0.5f - u * 0.11f - (tv - 0.5f) * 0.95f, 0.0f, 1.0f);
                        c = mixf(rgb565(214, 220, 214), rgb565(250, 252, 247), top);
                        if (lsd > -1.55f) {
                            c = mixf(c, rgb565(176, 184, 180), 0.45f);
                        }
                        float sw = lhw * 0.85f;
                        if (sw < 0.9f) {
                            sw = 0.9f;
                        }
                        float spec = clampf(1.0f - fabsf(u + lhw * 0.38f) / sw, 0.0f, 1.0f) *
                                     clampf(1.0f - fabsf(tv - 0.34f) / 0.30f, 0.0f, 1.0f);
                        c = add565(c, (int)(10.0f * spec), (int)(10.0f * spec), (int)(10.0f * spec));
                    }
                } else {
                    float lt = clampf(0.5f - u * 0.085f - (tv - 0.5f) * 0.62f, 0.0f, 1.0f);
                    c = mixf(rgb565(116, 12, 20), rgb565(222, 48, 50), 0.20f + 0.85f * lt);
                    if (depth < 1.9f) {
                        float b = 1.0f - depth / 1.9f;
                        float lit = clampf(0.5f - u * 0.10f - (tv - 0.5f) * 0.72f, 0.0f, 1.0f);
                        if (lit > 0.52f) {
                            c = mixf(c, rgb565(255, 152, 128), (lit - 0.30f) * b * 0.85f);
                        } else {
                            c = mixf(c, rgb565(62, 5, 9), (0.52f - lit) * b * 0.95f);
                        }
                    } else if (lsd < 1.35f) {
                        float lip = clampf(1.0f - (lsd - 0.5f) / 0.85f, 0.0f, 1.0f);
                        float lit = clampf(0.5f - u * 0.12f - (tv - 0.5f) * 0.9f, 0.0f, 1.0f);
                        if (lit > 0.5f) {
                            c = mixf(c, rgb565(252, 132, 108), lip * 0.55f);
                        } else {
                            c = mixf(c, rgb565(50, 4, 8), lip * 0.70f);
                        }
                    }
                }
                int al = cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f);
                bl_px(&row[x], c, al);
            }
        }
    }
}

static void mrg_screw(uint16_t *bg, float sx, float sy, float ang)
{
    mrg_sdisc(bg, sx, sy, 14.2f, rgb565(86, 90, 98), rgb565(18, 20, 24), 30.0f);
    mrg_sdisc(bg, sx, sy, 12.4f, rgb565(84, 88, 96), rgb565(206, 211, 216), 26.1f);
    int x0 = (int)(sx - 12.5f), x1 = (int)(sx + 12.5f) + 1;
    int y0 = (int)(sy - 12.5f), y1 = (int)(sy + 12.5f) + 1;
    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= CF_H) {
            continue;
        }
        float dy = (float)y + 0.5f - sy;
        uint16_t *row = &bg[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x >= CF_W) {
                continue;
            }
            float dx = (float)x + 0.5f - sx;
            float d2 = dx * dx + dy * dy;
            if (d2 > 11.2f * 11.2f) {
                continue;
            }
            float d = fast_sqrt(d2);
            float cov = 10.7f - d + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            float lt = clampf(0.5f - (dx * 0.5f + dy * 0.86f) / 22.0f, 0.0f, 1.0f);
            uint16_t c = mixf(rgb565(96, 100, 108), rgb565(188, 192, 198), lt);
            c = mulf(c, 0.92f + 0.08f * fast_sin(d * 3.4f + 0.6f));
            if (d < 2.2f) {
                c = mulf(c, 0.65f);
            }
            int al = cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f);
            bl_px(&row[x], c, al);
        }
    }
    float ca = (ang * 0.5f + 24.0f) * (CF_PI / 180.0f);
    float ux = mrg_cos(ca), uy = fast_sin(ca);
    float vx = -uy, vy = ux;
    const float arms[2][4] = {{ux, uy, 8.4f, 1.8f}, {vx, vy, 7.8f, 1.7f}};
    for (int i = 0; i < 2; i++) {
        float ax = arms[i][0], ay = arms[i][1], L = arms[i][2], hw = arms[i][3];
        capsule(bg, sx - ax * L - 0.45f, sy - ay * L - 0.45f, sx + ax * L - 0.45f, sy + ay * L - 0.45f, hw + 0.50f,
                hw + 0.50f, rgb565(168, 172, 180), 141);
    }
    for (int i = 0; i < 2; i++) {
        float ax = arms[i][0], ay = arms[i][1], L = arms[i][2], hw = arms[i][3];
        capsule(bg, sx - ax * L, sy - ay * L, sx + ax * L, sy + ay * L, hw, hw, rgb565(20, 22, 26), 256);
    }
    fill_disc(bg, sx, sy, 2.5f, rgb565(14, 16, 20), 256);
}

static void bake_mrg(uint16_t *bg, int year, int mon, int mday, bool valid)
{
    /* ---- 1) 基础扫描：紫壳 / 枪灰托架 / 八边形表圈 / 晶体边 / rehaut / 盘面 ---- */
    const float case1 = MRG_CASE + 1.5f;
    const float c2lim = (MRG_CASE + 0.5f) * (MRG_CASE + 0.5f);
    for (int y = 0; y < CF_H; y++) {
        float dy = (float)y + 0.5f - CF_CY;
        if (fabsf(dy) > case1) {
            continue;
        }
        uint16_t *row = &bg[(size_t)y * CF_W];
        for (int x = 0; x < CF_W; x++) {
            float dx = (float)x + 0.5f - CF_CX;
            if (fabsf(dx) > case1) {
                continue;
            }
            float r2 = dx * dx + dy * dy;
            if (r2 > c2lim) {
                continue;
            }
            float d = fast_sqrt(r2);
            float ccase = clampf(MRG_CASE - d + 0.5f, 0.0f, 1.0f);
            if (d < MRG_CRY - 1.0f) {
                row[x] = (d >= MRG_DIAL) ? mrg_rehaut_col(dx, dy, d) : mrg_dial_col(dx, dy, d);
                continue;
            }
            bl_px(&row[x], mrg_purple_col(dx, dy, d), (int)(ccase * 256.0f + 0.5f));
            if (d > MRG_CRY - 1.5f) {
                float sg = oct_sd(dx, dy, MRG_GUN);
                if (sg < 1.0f) {
                    int fa = oct_facet(dx, dy);
                    bl_px(&row[x], mrg_gun_col(dx, dy, sg, fa),
                          (int)(clampf(0.5f - sg, 0.0f, 1.0f) * ccase * 256.0f + 0.5f));
                }
                float so = oct_sd(dx, dy, MRG_A);
                if (so < 1.0f) {
                    int fa = oct_facet(dx, dy);
                    bl_px(&row[x], mrg_bezel_col(dx, dy, d, so, fa),
                          (int)(clampf(0.5f - so, 0.0f, 1.0f) * ccase * 256.0f + 0.5f));
                }
            }
            if (d < MRG_CRY + 1.0f) {
                float cov = clampf(MRG_CRY - d + 0.5f, 0.0f, 1.0f);
                uint16_t dc = (d >= MRG_DIAL) ? mrg_rehaut_col(dx, dy, d) : mrg_dial_col(dx, dy, d);
                bl_px(&row[x], dc, (int)(cov * 256.0f + 0.5f));
            }
        }
    }

    /* ---- 2) rehaut 分钟轨道 + 功能小标 ---- */
    for (int k = 1; k < 60; k++) {
        if (k % 5 == 0) {
            mrg_tick(bg, CF_CX, CF_CY, (float)k * 6.0f, 120.2f, 124.8f, 0.95f, rgb565(204, 208, 218), 235);
        } else {
            mrg_tick(bg, CF_CX, CF_CY, (float)k * 6.0f, 122.4f, 124.8f, 0.52f, rgb565(158, 164, 178), 184);
        }
    }
    {
        static const struct {
            const char *s;
            float a, r, cap;
        } labs[] = {{"C", -21.0f, 117.6f, 4.2f},   {"TIME", 17.0f, 117.4f, 3.6f}, {"M", 30.0f, 117.6f, 4.0f},
                    {"H", 40.0f, 117.6f, 4.0f},    {"L", -33.0f, 117.6f, 4.0f},   {"R", -42.0f, 117.6f, 4.0f},
                    {"OFF", -137.0f, 117.4f, 3.6f}, {"ON", -158.0f, 117.4f, 3.6f}, {"NO", 161.0f, 117.4f, 3.6f},
                    {"YES", 138.0f, 117.4f, 3.6f}};
        for (unsigned i = 0; i < sizeof(labs) / sizeof(labs[0]); i++) {
            sf_arc(bg, labs[i].s, labs[i].a, labs[i].r, labs[i].cap + 0.2f, 0.60f, rgb565(200, 204, 214), 1.3f, false,
                   CF_CX, CF_CY, 0, 0, 0);
        }
    }

    /* ---- 3) 12 点 24h 小盘 ---- */
    {
        float x = MRG_P24X, y = MRG_P24Y, R = 35.0f;
        mrg_gold_ring(bg, x, y, R - 1.0f, R);
        mrg_red_ring(bg, x, y, R - 6.1f, R - 1.0f);
        mrg_gold_ring(bg, x, y, R - 6.8f, R - 6.1f);
        float ri = R - 6.9f;
        int x0 = (int)(x - ri - 1.5f), x1 = (int)(x + ri + 1.5f) + 1;
        int y0 = (int)(y - ri - 1.5f), y1 = (int)(y + ri + 1.5f) + 1;
        for (int py = y0; py <= y1; py++) {
            float dy = (float)py + 0.5f - y;
            uint16_t *row = &bg[(size_t)py * CF_W];
            for (int px = x0; px <= x1; px++) {
                float dx = (float)px + 0.5f - x;
                float d = fast_sqrt(dx * dx + dy * dy);
                float cov = ri - d + 0.5f;
                if (cov <= 0.0f) {
                    continue;
                }
                float t = clampf(0.5f - (dx * 0.55f + dy * 0.8f) / (2.0f * ri) * 0.72f, 0.0f, 1.0f);
                uint16_t c = mixf(rgb565(16, 18, 28), rgb565(74, 80, 102), t);
                c = mulf(c, 0.94f + 0.10f * (fast_sin(dx * 2.4f) * 0.5f + 0.5f));
                bl_px(&row[px], c, cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f));
            }
        }
        for (int k = 0; k < 24; k++) {
            if (k % 12 == 0) {
                continue;
            }
            float a = (float)k * 15.0f;
            if (k % 6 == 0) {
                mrg_tick(bg, x, y, a, 22.0f, 27.2f, 0.80f, rgb565(228, 232, 240), 243);
            } else if (k % 3 == 0) {
                mrg_tick(bg, x, y, a, 23.6f, 27.2f, 0.58f, rgb565(208, 212, 222), 225);
            } else {
                mrg_tick(bg, x, y, a, 25.0f, 27.2f, 0.42f, rgb565(176, 182, 194), 184);
            }
        }
        sf_text(bg, x, y - 17.8f, "24", 5.2f, 0.92f, rgb565(238, 241, 246), 0.9f, 0, 0, 0);
        sf_text(bg, x, y + 18.2f, "12", 5.4f, 0.94f, rgb565(238, 241, 246), 0.9f, 0, 0, 0);
    }

    /* ---- 4) 8 点世界时间小盘（星期/LMH 红环 + 经纬网地球） ---- */
    {
        float x = MRG_PWTX, y = MRG_PWTY, R = 35.0f;
        mrg_gold_ring(bg, x, y, R - 1.0f, R);
        mrg_red_ring(bg, x, y, R - 7.4f, R - 1.0f);
        mrg_gold_ring(bg, x, y, R - 8.1f, R - 7.4f);
        float ri = R - 8.2f;
        int x0 = (int)(x - ri - 1.5f), x1 = (int)(x + ri + 1.5f) + 1;
        int y0 = (int)(y - ri - 1.5f), y1 = (int)(y + ri + 1.5f) + 1;
        for (int py = y0; py <= y1; py++) {
            float dy = (float)py + 0.5f - y;
            uint16_t *row = &bg[(size_t)py * CF_W];
            for (int px = x0; px <= x1; px++) {
                float dx = (float)px + 0.5f - x;
                float d = fast_sqrt(dx * dx + dy * dy);
                float cov = ri - d + 0.5f;
                if (cov <= 0.0f) {
                    continue;
                }
                float t = clampf(0.5f - (dx * 0.55f + dy * 0.8f) / (2.0f * ri) * 0.75f, 0.0f, 1.0f);
                uint16_t c = mixf(rgb565(10, 14, 24), rgb565(58, 66, 86), t);
                c = mulf(c, 1.0f + 0.012f * fast_sin(d * 2.1f));
                bl_px(&row[px], c, cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f));
            }
        }
        mrg_globe(bg, x - 5.0f, y + 3.2f, 17.8f);
        sf_arc(bg, "SMTWTFS", -33.5f, 31.4f, 4.30f, 0.92f, rgb565(244, 245, 244), 2.30f, false, x, y, 0, 0, 0);
        sf_arc(bg, "LMH", -138.0f, 31.4f, 4.30f, 0.92f, rgb565(244, 245, 244), 3.2f, true, x, y, 0, 0, 0);
        sf_text(bg, x, y - 21.0f, "N", 4.6f, 0.82f, rgb565(240, 242, 246), 1.5f, 0, 0, 0);
        sf_text(bg, x + 14.2f, y - 8.2f, "LAT.", 3.6f, 0.64f, rgb565(228, 232, 238), 0.7f, 0, 0, 0);
        sf_text(bg, x - 16.6f, y + 12.4f, "PM", 3.6f, 0.64f, rgb565(220, 224, 232), 0.7f, 0, 0, 0);
        sf_text(bg, x - 2.2f, y + 21.6f, "AT", 3.6f, 0.64f, rgb565(220, 224, 232), 0.7f, 0, 0, 0);
        sf_text(bg, x + 9.4f, y + 13.6f, "STD", 3.2f, 0.60f, rgb565(214, 218, 228), 0.6f, 0, 0, 0);
        sf_text(bg, x + 16.0f, y + 4.6f, "DST", 3.2f, 0.60f, rgb565(214, 218, 228), 0.6f, 0, 0, 0);
    }

    /* ---- 5) 6 点世界时间 12h 小盘 ---- */
    {
        float x = MRG_P6X, y = MRG_P6Y, R = 37.5f;
        mrg_gold_ring(bg, x, y, R - 1.0f, R);
        mrg_red_ring(bg, x, y, R - 6.5f, R - 1.0f);
        mrg_gold_ring(bg, x, y, R - 7.4f, R - 6.5f);
        float ri = R - 7.5f;
        int x0 = (int)(x - ri - 1.5f), x1 = (int)(x + ri + 1.5f) + 1;
        int y0 = (int)(y - ri - 1.5f), y1 = (int)(y + ri + 1.5f) + 1;
        for (int py = y0; py <= y1; py++) {
            float dy = (float)py + 0.5f - y;
            uint16_t *row = &bg[(size_t)py * CF_W];
            for (int px = x0; px <= x1; px++) {
                float dx = (float)px + 0.5f - x;
                float d = fast_sqrt(dx * dx + dy * dy);
                float cov = ri - d + 0.5f;
                if (cov <= 0.0f) {
                    continue;
                }
                float t = clampf(0.5f - (dx * 0.55f + dy * 0.82f) / (2.0f * ri) * 0.80f, 0.0f, 1.0f);
                uint16_t c = mixf(rgb565(44, 18, 26), rgb565(132, 64, 74), t);
                c = mulf(c, 0.94f + 0.10f * (fast_sin(dx * 2.3f + 0.8f * fast_sin(dy * 0.2f)) * 0.5f + 0.5f));
                c = mulf(c, 1.0f + 0.055f * fast_sin(d * 2.7f));
                bl_px(&row[px], c, cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f));
            }
        }
        for (int k = 0; k < 60; k++) {
            if (k % 30 == 0) {
                continue;
            }
            float a = (float)k * 6.0f;
            if (k % 15 == 0) {
                mrg_tick(bg, x, y, a, 19.2f, 26.8f, 0.80f, rgb565(232, 235, 242), 243);
            } else if (k % 5 == 0) {
                mrg_tick(bg, x, y, a, 22.0f, 26.8f, 0.52f, rgb565(210, 214, 224), 210);
            } else {
                mrg_tick(bg, x, y, a, 24.2f, 26.8f, 0.30f, rgb565(176, 166, 176), 141);
            }
        }
        sf_text(bg, x, y - 18.6f, "12", 5.6f, 0.96f, rgb565(238, 241, 246), 0.9f, 0, 0, 0);
        sf_text(bg, x, y + 18.8f, "6", 5.8f, 1.00f, rgb565(238, 241, 246), 1.5f, 0, 0, 0);
    }
    sf_text(bg, 134.5f, 229.5f, "P", 5.6f, 0.95f, rgb565(212, 215, 222), 1.5f, 1, rgb565(10, 12, 18), 0);
    sf_text(bg, 148.5f, 229.5f, "A", 5.6f, 0.95f, rgb565(212, 215, 222), 1.5f, 1, rgb565(10, 12, 18), 0);

    /* ---- 6) 红框夜光时标 ---- */
    mrg_marker(bg, 0.0f, 94.0f, 120.0f, 6.5f);
    for (int h = 1; h < 12; h++) {
        float r0 = 82.0f, r1 = 120.0f;
        if (h == 3) {
            r0 = 110.0f;
            r1 = 121.0f;
        } else if (h == 8) {
            r0 = 108.5f;
            r1 = 121.0f;
        } else if (h == 6) {
            r0 = 111.0f;
        } else if (h == 5 || h == 7) {
            r0 = 88.0f;
        } else if (h == 9) {
            r0 = 102.0f;
            r1 = 119.0f;
        } else if (h == 4) {
            r0 = 104.0f;
        } else if (h == 2 || h == 10) {
            r0 = 84.0f;
        }
        mrg_marker(bg, (float)h * 30.0f, r0, r1, 0.0f);
    }

    /* ---- 7a) 3 点位红框 LCD：星期 / NYC / CHI ---- */
    {
        const float lx = MRG_LCDX, ly = MRG_LCDY;
        const int ccx = (int)lx, ccy = (int)ly;
        for (int y = ccy - 29; y <= ccy + 29; y++) {
            uint16_t *row = &bg[(size_t)y * CF_W];
            int ay8 = 8 * y + 4 - 8 * ccy;
            if (ay8 < 0) {
                ay8 = -ay8;
            }
            float dy = (float)y + 0.5f - ly;
            for (int x = ccx - 21; x <= ccx + 21; x++) {
                int ax8 = 8 * x + 4 - 8 * ccx;
                if (ax8 < 0) {
                    ax8 = -ax8;
                }
                float dx = (float)x + 0.5f - lx;
                int so = rrect_wh_s8(ax8, ay8, 128, 208, 37); /* 16.0 x 26.0 cr 4.6 */
                if (so > 4) {
                    continue;
                }
                int cvo = 128 - 32 * so;
                if (cvo <= 0) {
                    continue;
                }
                if (cvo > 256) {
                    cvo = 256;
                }
                uint16_t c;
                if (so > -12) { /* 外暗边 1.5px */
                    float t = clampf(0.5f - (dx * 0.5f + dy * 0.86f) / 30.0f, 0.0f, 1.0f);
                    c = mixf(rgb565(54, 12, 16), rgb565(18, 4, 8), t);
                } else {
                    int sr = rrect_wh_s8(ax8, ay8, 116, 196, 30); /* 14.5 x 24.5 cr 3.8 */
                    if (sr > -3) {
                        float lt = clampf(0.5f - (dx * 0.5f + dy * 0.86f) / 30.0f, 0.0f, 1.0f);
                        c = mixf(rgb565(118, 14, 22), rgb565(226, 66, 60), lt);
                        if (sr > -9) {
                            c = mixf(c, rgb565(250, 150, 130), 0.35f * lt);
                        } else if (sr < -32) {
                            c = mulf(c, 0.70f);
                        }
                    } else {
                        int sl = rrect_wh_s8(ax8, ay8, 78, 158, 21); /* 9.7 x 19.7 cr 2.6 */
                        if (sl > -7) {
                            float t = clampf(0.5f - (dx * 0.5f + dy * 0.86f) / 26.0f, 0.0f, 1.0f);
                            c = mixf(rgb565(176, 172, 166), rgb565(224, 220, 212), t);
                        } else {
                            int sw = rrect_wh_s8(ax8, ay8, 70, 150, 17); /* 8.7 x 18.7 cr 2.1 */
                            if (sw < 3) {
                                float t = clampf((dy + 22.0f) / 44.0f, 0.0f, 1.0f);
                                c = mixf(rgb565(8, 11, 9), rgb565(22, 28, 24), t);
                            } else {
                                c = rgb565(14, 16, 14);
                            }
                        }
                    }
                }
                bl_px(&row[x], c, cvo);
            }
        }
        capsule(bg, lx - 6.6f, ly - 10.7f, lx + 6.6f, ly - 10.7f, 0.38f, 0.38f, rgb565(142, 154, 146), 205);
        capsule(bg, lx - 6.6f, ly + 2.0f, lx + 6.6f, ly + 2.0f, 0.38f, 0.38f, rgb565(142, 154, 146), 205);
        static const char *const k_wd[7] = {"MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"};
        const char *wd = "---";
        if (valid && mday >= 1 && mday <= 31) {
            static const int t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
            int yy = year > 0 ? year : 2000;
            int mm = (mon >= 1 && mon <= 12) ? mon : 1;
            int w = (yy + yy / 4 - yy / 100 + yy / 400 + t[mm - 1] + mday) % 7; /* 0=Sun */
            wd = k_wd[(w + 6) % 7];
        }
        sf_text(bg, lx, ly - 15.6f, wd, 4.2f, 0.52f, rgb565(164, 190, 174), 1.0f, 0, 0, 0);
        sf_text(bg, lx, ly - 4.2f, "NYC", 6.2f, 0.86f, rgb565(234, 244, 238), 1.9f, 1, rgb565(2, 4, 3), 0);
        sf_text(bg, lx, ly + 9.0f, "CHI", 6.2f, 0.86f, rgb565(234, 244, 238), 1.9f, 1, rgb565(2, 4, 3), 0);
    }

    /* ---- 7b) 4 点位菱形日期窗（斜边金属框 + 黑玻璃高光 + 平滑大字） ---- */
    {
        const float dx0 = MRG_DATE_X, dy0 = MRG_DATE_Y;
        const int dcx = (int)dx0, dcy = (int)dy0;
        for (int y = dcy - 23; y <= dcy + 23; y++) {
            uint16_t *row = &bg[(size_t)y * CF_W];
            float dy = (float)y + 0.5f - dy0;
            for (int x = dcx - 23; x <= dcx + 23; x++) {
                float dx = (float)x + 0.5f - dx0;
                float a = fabsf(dx) + fabsf(dy);
                if (a > 22.2f) {
                    continue;
                }
                float cov = 0.5f - (a - 21.8f) * 0.70710678f;
                if (cov <= 0.0f) {
                    continue;
                }
                if (cov > 1.0f) {
                    cov = 1.0f;
                }
                uint16_t c;
                if (a > 18.5f) {
                    float e = (a - 18.5f) / 3.3f;
                    float lt = clampf(0.5f - (dx * 0.55f + dy * 0.83f) / 30.0f, 0.0f, 1.0f);
                    c = mixf(rgb565(54, 58, 66), rgb565(198, 202, 208), lt);
                    c = mulf(c, 0.80f + 0.30f * fast_sin(CF_PI * e));
                    if (e > 0.86f) {
                        c = rgb565(36, 38, 44);
                    } else if (e < 0.16f) {
                        c = mulf(c, 0.55f);
                    }
                } else {
                    float lt = clampf(0.5f - (dx + dy) / 34.0f, 0.0f, 1.0f);
                    c = mixf(rgb565(8, 9, 13), rgb565(36, 40, 48), lt * 0.75f + 0.25f * (1.0f - a / 18.5f));
                    float gl = clampf(1.0f - fabsf((dx + dy) * 0.7f + 8.0f) / 4.5f, 0.0f, 1.0f);
                    c = add565(c, (int)(46.0f * gl * gl), (int)(50.0f * gl * gl), (int)(56.0f * gl * gl));
                }
                bl_px(&row[x], c, (int)(cov * 256.0f + 0.5f));
            }
        }
        char dt[3];
        if (valid && mday >= 1 && mday <= 31) {
            if (mday < 10) {
                dt[0] = (char)('0' + mday);
                dt[1] = '\0';
            } else {
                dt[0] = (char)('0' + mday / 10);
                dt[1] = (char)('0' + mday % 10);
                dt[2] = '\0';
            }
        } else {
            dt[0] = '-';
            dt[1] = '-';
            dt[2] = '\0';
        }
        if (dt[1] == '\0') {
            sf_text(bg, dx0, dy0, dt, 17.0f, 1.95f, rgb565(242, 244, 247), 1.5f, 1, rgb565(8, 10, 14), 0);
        } else {
            sf_text(bg, dx0, dy0, dt, 11.4f, 1.25f, rgb565(242, 244, 247), 1.0f, 1, rgb565(8, 10, 14), 0);
        }
    }

    /* ---- 8) 中央红字 MR-G / CASIO ---- */
    sf_text(bg, 231.0f, 172.5f, "MR-G", 11.0f, 1.55f, rgb565(214, 38, 46), 2.0f, 3, rgb565(58, 8, 12),
            rgb565(252, 112, 96));
    sf_text(bg, 231.0f, 187.5f, "CASIO", 6.4f, 0.86f, rgb565(234, 237, 240), 1.6f, 1, rgb565(10, 10, 16), 0);

    /* ---- 9) 表圈：4 颗十字螺丝 + G-SHOCK / MR-G 刻字 ---- */
    {
        static const float sa[4] = {32.0f, 148.0f, 212.0f, 328.0f};
        for (int k = 0; k < 4; k++) {
            pt_t sc = polar(sa[k], 145.5f);
            mrg_screw(bg, sc.x, sc.y, sa[k]);
        }
    }
    sf_arc(bg, "G-SHOCK", 0.0f, 144.0f, 12.8f, 1.45f, rgb565(180, 184, 190), 4.1f, false, CF_CX, CF_CY, 3,
           rgb565(24, 26, 30), rgb565(220, 224, 228));
    sf_arc(bg, "MR-G", 180.0f, 145.0f, 12.8f, 1.45f, rgb565(180, 184, 190), 7.0f, true, CF_CX, CF_CY, 3,
           rgb565(24, 26, 30), rgb565(220, 224, 228));

    /* ---- 10) 晶体反光（很轻的斜向光带） ---- */
    for (int y = 0; y < CF_H; y++) {
        float dy = (float)y + 0.5f - CF_CY;
        uint16_t *row = &bg[(size_t)y * CF_W];
        for (int x = 0; x < CF_W; x++) {
            float dx = (float)x + 0.5f - CF_CX;
            float d = fast_sqrt(dx * dx + dy * dy);
            if (d > MRG_CRY - 0.5f) {
                continue;
            }
            float s = dx * 0.68f + dy * 0.73f;
            float b1 = clampf(1.0f - fabsf(s + 42.0f) / 40.0f, 0.0f, 1.0f);
            float b2 = clampf(1.0f - fabsf(s - 54.0f) / 15.0f, 0.0f, 1.0f);
            float al = (0.065f * b1 * b1 + 0.034f * b2 * b2) * clampf(MRG_CRY - d, 0.0f, 1.0f);
            if (al > 0.004f) {
                bl_px(&row[x], rgb565(186, 202, 224), (int)(al * 256.0f + 0.5f));
            }
        }
    }
}


void clk_face_bake(int style, int year, int mon, int mday, bool valid)
{
    uint16_t *bg = ts_bg;
    if (!bg) {
        return;
    }
    switch (style) {
    case 0:
        bake_emerald(bg, mday, valid);
        break;
    case 1:
        bake_panda(bg, mday, valid);
        break;
    case 2:
        bake_octagon(bg, mday, valid);
        break;
    case 3:
        bake_oak(bg, mday, valid);
        break;
    default:
        bake_mrg(bg, year, mon, mday, valid);
        break;
    }
}

/* ---------------- 动态指针（写入 ts_fb 并标脏） ---------------- */
static void dirty_seg(float x0, float y0, float x1, float y1, float w)
{
    int xa = (int)(fminf(x0, x1) - w - 2.0f);
    int xb = (int)(fmaxf(x0, x1) + w + 2.0f) + 1;
    int ya = (int)(fminf(y0, y1) - w - 2.0f);
    int yb = (int)(fmaxf(y0, y1) + w + 2.0f) + 1;
    if (xa < 0) {
        xa = 0;
    }
    if (ya < 0) {
        ya = 0;
    }
    if (xb > CF_W - 1) {
        xb = CF_W - 1;
    }
    if (yb > CF_H - 1) {
        yb = CF_H - 1;
    }
    if (xb >= xa && yb >= ya) {
        ts_add_rect(xa, ya, xb - xa + 1, yb - ya + 1);
    }
}

static void dirty_disc(float cx, float cy, float r)
{
    int xa = (int)(cx - r) - 1, xb = (int)(cx + r) + 1;
    int ya = (int)(cy - r) - 1, yb = (int)(cy + r) + 1;
    if (xa < 0) {
        xa = 0;
    }
    if (ya < 0) {
        ya = 0;
    }
    if (xb > CF_W - 1) {
        xb = CF_W - 1;
    }
    if (yb > CF_H - 1) {
        yb = CF_H - 1;
    }
    if (xb >= xa && yb >= ya) {
        ts_add_rect(xa, ya, xb - xa + 1, yb - ya + 1);
    }
}

/* MR-G 小盘指针（锥形胶囊 + 投影 + 标脏） */
static void mrg_subh(float sx, float sy, float ang, float back, float tip, float w0, float w1, uint16_t col,
                     bool shadow)
{
    float a = ang * (CF_PI / 180.0f);
    float dx = fast_sin(a), dy = -mrg_cos(a);
    float x0 = sx - dx * back, y0 = sy - dy * back;
    float x1 = sx + dx * tip, y1 = sy + dy * tip;
    if (shadow) {
        capsule(ts_fb, x0 + 0.6f, y0 + 0.8f, x1 + 0.6f, y1 + 0.8f, w0, w1, rgb565(6, 8, 12), 115);
    }
    capsule(ts_fb, x0, y0, x1, y1, w0, w1, col, 256);
    dirty_seg(x0, y0, x1, y1, w0 + 3.0f);
}

/* MR-G 剑针：分面银色金属框（左上亮/右下暗）+ 白色夜光芯 + 外沿高光 */
static void mrg_sword(float ang, float back, float tip, float hw_base, float hw_mid, float lume_end, float lw0,
                      float lw1, float lume_start)
{
    float a = ang * (CF_PI / 180.0f);
    float ux = fast_sin(a), uy = -mrg_cos(a);
    float vx = mrg_cos(a), vy = fast_sin(a);
    float lit_dot = vx * (-0.6f) + vy * (-0.8f);
    pt_t p0 = {CF_CX + ux * (-back), CF_CY + uy * (-back)};
    pt_t p1 = {CF_CX + ux * tip, CF_CY + uy * tip};
    float mm = hw_base + 3.0f;
    int x0 = (int)(fminf(p0.x, p1.x) - mm), x1 = (int)(fmaxf(p0.x, p1.x) + mm) + 1;
    int y0 = (int)(fminf(p0.y, p1.y) - mm), y1 = (int)(fmaxf(p0.y, p1.y) + mm) + 1;
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > CF_W - 1) {
        x1 = CF_W - 1;
    }
    if (y1 > CF_H - 1) {
        y1 = CF_H - 1;
    }
    float sh = tip * 0.62f;
    for (int y = y0; y <= y1; y++) {
        float py = (float)y + 0.5f - CF_CY;
        uint16_t *row = &ts_fb[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            float px = (float)x + 0.5f - CF_CX;
            float u = px * ux + py * uy;
            if (u < -back - 0.5f || u > tip + 0.5f) {
                continue;
            }
            float v = px * vx + py * vy;
            float w;
            if (u < 0.0f) {
                w = 0.9f + (hw_base - 0.9f) * clampf((u + back) / back, 0.0f, 1.0f);
            } else if (u <= sh) {
                w = hw_base + (hw_mid - hw_base) * clampf(u / sh, 0.0f, 1.0f);
            } else {
                float q = (tip - u) / (tip - sh);
                if (q <= 0.0f) {
                    continue;
                }
                float q3 = q * q * q;
                w = hw_mid * fast_sqrt(fast_sqrt(q3));
            }
            float av = fabsf(v);
            if (w <= 0.0f || av > w + 0.9f) {
                continue;
            }
            float cov = w - av + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            int al = cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f);
            float fac = clampf(0.5f + 0.5f * (v >= 0.0f ? 1.0f : -1.0f) * lit_dot, 0.0f, 1.0f);
            float wl = 0.0f;
            if (u >= lume_start && u <= lume_end) {
                float t = clampf((u - lume_start) / (lume_end - lume_start), 0.0f, 1.0f);
                wl = lw0 + (lw1 - lw0) * t;
            }
            uint16_t c;
            if (wl > 0.4f && av <= wl + 0.75f) {
                if (av > wl - 0.45f) {
                    c = rgb565(86, 92, 102);
                } else {
                    c = mixf(rgb565(212, 216, 214), rgb565(250, 251, 249), fac);
                }
            } else {
                c = mixf(rgb565(98, 104, 116), rgb565(240, 243, 247), fac);
                if (w - av < 0.85f) {
                    c = mixf(c, rgb565(250, 252, 254), 0.25f + 0.45f * fac);
                }
            }
            bl_px(&row[x], c, al);
        }
    }
    dirty_seg(p0.x, p0.y, p1.x, p1.y, hw_mid + 3.0f);
}

/* MR-G 红秒针：细针 + 菱形配重 + 高光边 + 标脏 */
static void mrg_sec(float ang, float back, float tip)
{
    pt_t pb = polar(ang, -back), pt = polar(ang, tip);
    capsule(ts_fb, pb.x + 0.7f, pb.y + 0.9f, pt.x + 0.7f, pt.y + 0.9f, 0.9f, 0.4f, rgb565(6, 8, 12), 102);
    capsule(ts_fb, pb.x, pb.y, pt.x, pt.y, 0.90f, 0.30f, rgb565(212, 40, 44), 256);
    float a = ang * (CF_PI / 180.0f);
    float ux = fast_sin(a), uy = -mrg_cos(a);
    float vx = mrg_cos(a), vy = fast_sin(a);
    pt_t pc = polar(ang, -back * 0.55f);
    float pts[8] = {pc.x + ux * 5.0f, pc.y + uy * 5.0f, pc.x + vx * 2.5f, pc.y + vy * 2.5f,
                    pc.x - ux * 5.0f, pc.y - uy * 5.0f, pc.x - vx * 2.5f, pc.y - vy * 2.5f};
    poly(ts_fb, pts, 4, rgb565(210, 38, 42), 256);
    capsule(ts_fb, pc.x + ux * 4.0f, pc.y + uy * 4.0f, pc.x - ux * 4.0f, pc.y - uy * 4.0f, 0.55f, 0.55f,
            rgb565(246, 112, 96), 205);
    pt_t p4 = polar(ang, 4.0f), p40 = polar(ang, 40.0f);
    capsule(ts_fb, p4.x, p4.y, p40.x, p40.y, 0.28f, 0.20f, rgb565(250, 150, 130), 192);
    dirty_seg(pb.x, pb.y, pt.x, pt.y, 7.0f);
}

static void hand_caps(float ang, float back, float tip, float w0, float w1, uint16_t col, bool lume, float lw,
                      float ls, float le, uint16_t lumec, float dw)
{
    pt_t a = polar(ang, -back), b = polar(ang, tip);
    capsule(ts_fb, a.x, a.y, b.x, b.y, w0, w1, col, 256);
    if (lume) {
        pt_t c = polar(ang, ls), d = polar(ang, le);
        capsule(ts_fb, c.x, c.y, d.x, d.y, lw, lw, lumec, 256);
    }
    dirty_seg(a.x, a.y, b.x, b.y, dw);
}

void clk_face_draw(int style, int hh, int mm, int ss, bool valid)
{
    if (style < 0 || style >= CLK_STYLE_COUNT) {
        style = 0;
    }
    if (!valid) {
        hh = 10;
        mm = 10;
        ss = 0;
    }
    float ah = ((float)(hh % 12) + (float)mm / 60.0f + (float)ss / 3600.0f) * 30.0f;
    float am = ((float)mm + (float)ss / 60.0f) * 6.0f;
    float as = (float)ss * 6.0f;

    if (style == 0) {
        const uint16_t lume = rgb565(207, 233, 214);
        const uint16_t steel = rgb565(214, 222, 221);
        const uint16_t lsec = rgb565(226, 244, 228);
        hand_caps(ah, 16.0f, 78.0f, 4.0f, 2.5f, steel, true, 1.5f, 8.0f, 68.0f, lume, 5.5f);
        hand_caps(am, 18.0f, 112.0f, 3.0f, 1.75f, steel, true, 1.2f, 10.0f, 102.0f, lume, 4.5f);
        hand_caps(as, 24.0f, 134.0f, 0.8f, 0.8f, lsec, false, 0.0f, 0.0f, 0.0f, 0, 2.6f);
        pt_t bp = polar(as, 134.0f);
        fill_disc(ts_fb, bp.x, bp.y, 4.0f, rgb565(236, 246, 232), 256);
        dirty_disc(bp.x, bp.y, 5.0f);
        fill_disc(ts_fb, CF_CX, CF_CY, 5.5f, rgb565(192, 202, 200), 256);
        fill_disc(ts_fb, CF_CX, CF_CY, 2.7f, lume, 256);
        dirty_disc(CF_CX, CF_CY, 6.5f);
    } else if (style == 1) {
        const uint16_t hcol = rgb565(16, 18, 20);
        const uint16_t lume2 = rgb565(242, 242, 236);
        const uint16_t lsec = rgb565(224, 72, 46);
        hand_caps(ah, 16.0f, 76.0f, 3.5f, 2.25f, hcol, true, 1.25f, 4.0f, 66.0f, lume2, 5.0f);
        hand_caps(am, 18.0f, 110.0f, 2.75f, 1.6f, hcol, true, 1.0f, 2.0f, 100.0f, lume2, 4.2f);
        hand_caps(as, 26.0f, 132.0f, 0.7f, 0.7f, lsec, false, 0.0f, 0.0f, 0.0f, 0, 2.6f);
        fill_disc(ts_fb, CF_CX, CF_CY, 6.2f, rgb565(170, 175, 175), 256);
        fill_disc(ts_fb, CF_CX, CF_CY, 5.0f, rgb565(18, 20, 22), 256);
        dirty_disc(CF_CX, CF_CY, 7.0f);
        const float sx[3] = {114.0f, 180.0f, 246.0f};
        const float sy[3] = {180.0f, 246.0f, 180.0f};
        float angs[3] = {as, am, ((float)hh + (float)mm / 60.0f) / 24.0f * 360.0f};
        const float lens[3] = {28.0f, 26.0f, 24.0f};
        const float backs[3] = {6.0f, 6.0f, 5.0f};
        for (int i = 0; i < 3; i++) {
            float rad = angs[i] * (CF_PI / 180.0f);
            float ux = sinf(rad), uy = -cosf(rad);
            float x0 = sx[i] - ux * backs[i], y0 = sy[i] - uy * backs[i];
            float x1 = sx[i] + ux * lens[i], y1 = sy[i] + uy * lens[i];
            capsule(ts_fb, x0, y0, x1, y1, 0.85f, 0.85f, rgb565(228, 226, 216), 256);
            fill_disc(ts_fb, sx[i], sy[i], 2.4f, rgb565(170, 174, 174), 256);
            fill_disc(ts_fb, sx[i], sy[i], 1.2f, rgb565(30, 32, 34), 256);
            dirty_seg(x0, y0, x1, y1, 3.0f);
        }
    } else if (style == 2) {
        const uint16_t steel = rgb565(217, 223, 225);
        const uint16_t lume2 = rgb565(205, 224, 240);
        const uint16_t lsec = rgb565(245, 250, 252);
        hand_caps(ah, 16.0f, 76.0f, 3.5f, 2.5f, steel, true, 1.4f, 6.0f, 68.0f, lume2, 5.0f);
        hand_caps(am, 18.0f, 112.0f, 2.75f, 1.9f, steel, true, 1.2f, 4.0f, 102.0f, lume2, 4.2f);
        hand_caps(as, 22.0f, 132.0f, 0.8f, 0.8f, lsec, false, 0.0f, 0.0f, 0.0f, 0, 2.6f);
        fill_disc(ts_fb, CF_CX, CF_CY, 5.2f, rgb565(200, 208, 212), 256);
        fill_disc(ts_fb, CF_CX, CF_CY, 2.2f, rgb565(120, 128, 132), 256);
        dirty_disc(CF_CX, CF_CY, 6.2f);
    } else if (style == 3) {
        /* 橡树数显：白色粗针 + 尾端配重圆点 */
        const uint16_t steel = rgb565(222, 228, 231);
        const uint16_t lume2 = rgb565(204, 226, 244);
        const uint16_t lsec = rgb565(236, 240, 242);
        hand_caps(ah, 17.0f, 78.0f, 4.6f, 4.6f, steel, true, 2.0f, 4.0f, 66.0f, lume2, 6.6f);
        hand_caps(am, 19.0f, 112.0f, 3.5f, 3.5f, steel, true, 1.5f, 2.0f, 100.0f, lume2, 5.2f);
        hand_caps(as, 22.0f, 125.0f, 0.75f, 0.75f, lsec, false, 0.0f, 0.0f, 0.0f, 0, 2.6f);
        pt_t bp = polar(as, -16.0f);
        fill_disc(ts_fb, bp.x, bp.y, 3.2f, lsec, 256);
        dirty_disc(bp.x, bp.y, 4.2f);
        fill_disc(ts_fb, CF_CX, CF_CY, 5.6f, rgb565(196, 204, 208), 256);
        fill_disc(ts_fb, CF_CX, CF_CY, 2.2f, rgb565(84, 90, 96), 256);
        dirty_disc(CF_CX, CF_CY, 6.6f);
    } else {
        /* MR-G 月山：小盘针（带投影）→ 分面银色剑针（白夜光芯）→ 红秒针 → 轴心 */
        float a24 = (((float)(hh % 24) + (float)mm / 60.0f) / 24.0f) * 360.0f;
        /* 世界时间 = 纽约 UTC-5（本地 UTC+8 → 减 13 小时） */
        int wh = (hh + 11) % 24;
        float awh = ((float)(wh % 12) + ((float)mm + (float)ss / 60.0f) / 60.0f) * 30.0f;
        float awm = ((float)mm + (float)ss / 60.0f) * 6.0f;
        mrg_subh(MRG_P24X, MRG_P24Y, a24, 4.0f, 20.5f, 1.15f, 0.42f, rgb565(234, 236, 240), true);
        mrg_subh(MRG_PWTX, MRG_PWTY, awm, 4.0f, 19.5f, 0.95f, 0.36f, rgb565(230, 233, 238), true);
        mrg_subh(MRG_PWTX, MRG_PWTY, awh, 3.6f, 12.5f, 1.35f, 0.50f, rgb565(216, 44, 48), true);
        mrg_subh(MRG_P6X, MRG_P6Y, awm, 4.0f, 20.5f, 1.05f, 0.40f, rgb565(232, 234, 238), true);
        mrg_subh(MRG_P6X, MRG_P6Y, awh, 3.6f, 13.0f, 1.25f, 0.48f, rgb565(226, 206, 166), true);
        const float hx[3] = {MRG_P24X, MRG_PWTX, MRG_P6X};
        const float hy[3] = {MRG_P24Y, MRG_PWTY, MRG_P6Y};
        for (int i = 0; i < 3; i++) {
            fill_disc(ts_fb, hx[i] + 0.5f, hy[i] + 0.6f, 2.9f, rgb565(8, 10, 14), 115);
            mrg_sdisc(ts_fb, hx[i], hy[i], 2.7f, rgb565(118, 124, 134), rgb565(238, 241, 245), 5.4f);
            fill_disc(ts_fb, hx[i], hy[i], 1.1f, rgb565(42, 46, 52), 256);
            dirty_disc(hx[i], hy[i], 3.6f);
        }
        pt_t hs = polar(ah, -10.0f), he = polar(ah, 58.0f);
        capsule(ts_fb, hs.x + 1.2f, hs.y + 1.6f, he.x + 1.2f, he.y + 1.6f, 4.4f, 1.8f, rgb565(4, 6, 10), 102);
        pt_t ms = polar(am, -12.0f), me = polar(am, 101.0f);
        capsule(ts_fb, ms.x + 1.2f, ms.y + 1.6f, me.x + 1.2f, me.y + 1.6f, 3.4f, 1.2f, rgb565(4, 6, 10), 102);
        mrg_sword(ah, 13.0f, 62.0f, 5.9f, 5.0f, 51.0f, 1.85f, 1.15f, 8.0f);
        mrg_sword(am, 16.0f, 108.0f, 4.8f, 4.2f, 98.0f, 1.55f, 0.95f, 9.0f);
        mrg_sec(as, 26.0f, 111.0f);
        fill_disc(ts_fb, CF_CX + 0.6f, CF_CY + 0.8f, 6.6f, rgb565(8, 10, 14), 115);
        mrg_sdisc(ts_fb, CF_CX, CF_CY, 6.2f, rgb565(116, 122, 132), rgb565(238, 241, 245), 12.4f);
        fill_ring(ts_fb, CF_CX, CF_CY, 4.1f, 4.9f, rgb565(50, 54, 62), 256);
        mrg_sdisc(ts_fb, CF_CX, CF_CY, 3.8f, rgb565(138, 144, 154), rgb565(216, 220, 224), 7.6f);
        fill_disc(ts_fb, CF_CX, CF_CY, 1.5f, rgb565(40, 44, 50), 256);
        dirty_disc(CF_CX, CF_CY, 8.0f);
    }
}
