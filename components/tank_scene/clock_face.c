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
 *  - 深紫色钛壳外圈 168..170.6；Cobarion 拉丝表圈 131..168（内缘三日月镜面切面、
 *    4 颗十字螺丝、G-SHOCK / MR-G 刻字）；
 *  - 黑色 rehaut 环带 118..131（60 分钟刻度 + C/TIME/M/H/L/R/OFF/ON/NO/YES 小标）；
 *  - 盘面 r≤118：12 点 24h 小盘、8 点世界时间盘（星期/LMH 红环 + 经纬网地球 + LAT./STD/DST）、
 *    6 点世界时间 12h 小盘、3 点红框 LCD（星期 + NYC/CHI）、红框夜光时标、红字 MR-G / CASIO；
 *  - 动态指针：三根主针（银剑 + 红芯、红秒针）+ 三个小盘针（本地 24h、纽约时/分、纽约 12h）。
 */
#define MRG_OUT 168.0f
#define MRG_VIO 170.6f
#define MRG_IN 131.0f
#define MRG_DIAL 118.0f
#define MRG_P24X 180.0f
#define MRG_P24Y 124.0f
#define MRG_PWTX 108.0f
#define MRG_PWTY 193.0f
#define MRG_P6X 183.0f
#define MRG_P6Y 252.0f
#define MRG_LCDX 283.0f
#define MRG_LCDY 181.0f
#define MRG_DATE_X 253.0f
#define MRG_DATE_Y 226.0f

/* 5x7 字库（bit4=左）：0-9 - . A-Z 空格（与预览脚本 FONT5 一致） */
static const char k_f5_chars[] = "0123456789-.ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const uint8_t k_f5[][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
    {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06},
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},
    {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E},
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10},
    {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E}, {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
    {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C},
    {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F},
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11},
    {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10},
    {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11},
    {0x0E, 0x11, 0x10, 0x0E, 0x01, 0x11, 0x0E}, {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04},
    {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}, {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11},
    {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F},
};
/* 3x5 小字库（bit2=左）：用于 rehaut 功能小标与小盘内文字 */
static const char k_f3_chars[] = "0123456789-.ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const uint8_t k_f3[][5] = {
    {0x07, 0x05, 0x05, 0x05, 0x07}, {0x02, 0x06, 0x02, 0x02, 0x07}, {0x06, 0x01, 0x02, 0x04, 0x07},
    {0x06, 0x01, 0x02, 0x01, 0x06}, {0x05, 0x05, 0x07, 0x01, 0x01}, {0x07, 0x04, 0x06, 0x01, 0x06},
    {0x03, 0x04, 0x07, 0x05, 0x07}, {0x07, 0x01, 0x02, 0x02, 0x02}, {0x07, 0x05, 0x07, 0x05, 0x07},
    {0x07, 0x05, 0x07, 0x01, 0x06}, {0x00, 0x00, 0x07, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00, 0x02},
    {0x02, 0x05, 0x07, 0x05, 0x05}, {0x06, 0x05, 0x06, 0x05, 0x06}, {0x03, 0x04, 0x04, 0x04, 0x03},
    {0x06, 0x05, 0x05, 0x05, 0x06}, {0x07, 0x04, 0x06, 0x04, 0x07}, {0x07, 0x04, 0x06, 0x04, 0x04},
    {0x03, 0x04, 0x05, 0x05, 0x03}, {0x05, 0x05, 0x07, 0x05, 0x05}, {0x07, 0x02, 0x02, 0x02, 0x07},
    {0x01, 0x01, 0x01, 0x05, 0x02}, {0x05, 0x05, 0x06, 0x05, 0x05}, {0x04, 0x04, 0x04, 0x04, 0x07},
    {0x05, 0x07, 0x07, 0x05, 0x05}, {0x05, 0x07, 0x05, 0x05, 0x05}, {0x02, 0x05, 0x05, 0x05, 0x02},
    {0x06, 0x05, 0x06, 0x04, 0x04}, {0x02, 0x05, 0x05, 0x06, 0x03}, {0x06, 0x05, 0x06, 0x05, 0x05},
    {0x03, 0x04, 0x02, 0x01, 0x06}, {0x07, 0x02, 0x02, 0x02, 0x02}, {0x05, 0x05, 0x05, 0x05, 0x07},
    {0x05, 0x05, 0x05, 0x05, 0x02}, {0x05, 0x05, 0x07, 0x07, 0x05}, {0x05, 0x05, 0x02, 0x05, 0x05},
    {0x05, 0x05, 0x02, 0x02, 0x02}, {0x07, 0x01, 0x02, 0x04, 0x07},
};

static const uint8_t *f5_rows(char ch)
{
    const char *p = (ch != ' ' && ch != '\0') ? strchr(k_f5_chars, ch) : NULL;
    return p ? k_f5[p - k_f5_chars] : NULL;
}

static const uint8_t *f3_rows(char ch)
{
    const char *p = (ch != ' ' && ch != '\0') ? strchr(k_f3_chars, ch) : NULL;
    return p ? k_f3[p - k_f3_chars] : NULL;
}

/* 直排 5x7 文字（居中于 cx,cy；像素块 sc×sc；gap 为字符间隔 px；shadow 为右下 1px 暗影） */
static void mrg_text5(uint16_t *buf, float cx, float cy, const char *s, int sc, uint16_t col, int gap, bool shadow,
                      uint16_t shcol)
{
    int n = (int)strlen(s);
    int cw = 5 * sc;
    int tw = n * cw + (n - 1) * gap;
    float x0 = cx - (float)tw * 0.5f;
    float y0 = cy - (float)(7 * sc) * 0.5f;
    for (int pass = shadow ? 0 : 1; pass < 2; pass++) {
        uint16_t pc = pass == 0 ? shcol : col;
        int ox = pass == 0 ? 1 : 0, oy = pass == 0 ? 1 : 0;
        for (int i = 0; i < n; i++) {
            const uint8_t *rows = f5_rows(s[i]);
            if (!rows) {
                continue;
            }
            for (int ry = 0; ry < 7; ry++) {
                uint8_t bits = rows[ry];
                for (int cxi = 0; cxi < 5; cxi++) {
                    if (!(bits & (1u << (4 - cxi)))) {
                        continue;
                    }
                    int px0 = (int)lroundf(x0 + (float)(i * (cw + gap) + cxi * sc)) + ox;
                    int py0 = (int)lroundf(y0 + (float)(ry * sc)) + oy;
                    for (int yy = 0; yy < sc; yy++) {
                        int py = py0 + yy;
                        if (py < 0 || py >= CF_H) {
                            continue;
                        }
                        uint16_t *row = &buf[(size_t)py * CF_W];
                        for (int xx = 0; xx < sc; xx++) {
                            int px = px0 + xx;
                            if (px >= 0 && px < CF_W) {
                                row[px] = pc;
                            }
                        }
                    }
                }
            }
        }
    }
}

/* 直排 3x5 文字 */
static void mrg_text3(uint16_t *buf, float cx, float cy, const char *s, int sc, uint16_t col, int gap, bool shadow,
                      uint16_t shcol)
{
    int n = (int)strlen(s);
    int cw = 3 * sc;
    int tw = n * cw + (n - 1) * gap;
    float x0 = cx - (float)tw * 0.5f;
    float y0 = cy - (float)(5 * sc) * 0.5f;
    for (int pass = shadow ? 0 : 1; pass < 2; pass++) {
        uint16_t pc = pass == 0 ? shcol : col;
        int ox = pass == 0 ? 1 : 0, oy = pass == 0 ? 1 : 0;
        for (int i = 0; i < n; i++) {
            const uint8_t *rows = f3_rows(s[i]);
            if (!rows) {
                continue;
            }
            for (int ry = 0; ry < 5; ry++) {
                uint8_t bits = rows[ry];
                for (int cxi = 0; cxi < 3; cxi++) {
                    if (!(bits & (1u << (2 - cxi)))) {
                        continue;
                    }
                    int px0 = (int)lroundf(x0 + (float)(i * (cw + gap) + cxi * sc)) + ox;
                    int py0 = (int)lroundf(y0 + (float)(ry * sc)) + oy;
                    for (int yy = 0; yy < sc; yy++) {
                        int py = py0 + yy;
                        if (py < 0 || py >= CF_H) {
                            continue;
                        }
                        uint16_t *row = &buf[(size_t)py * CF_W];
                        for (int xx = 0; xx < sc; xx++) {
                            int px = px0 + xx;
                            if (px >= 0 && px < CF_W) {
                                row[px] = pc;
                            }
                        }
                    }
                }
            }
        }
    }
}

/* 沿圆弧排布的文字（ang_c 为字串中心角，0=12 点方向；ocx,ocy 为圆心）。
 * 每像素反算到字形局部坐标并 2×2 亚采样（4 级抗锯齿），按 (阴影, 前景) 两遍绘制。 */
static void mrg_arc_text(uint16_t *buf, const char *s, float ang_c, float r, int sc, uint16_t col, bool small,
                         float gap_px, bool shadow, uint16_t shcol, float ocx, float ocy)
{
    int n = (int)strlen(s);
    int w = small ? 3 : 5;
    int h = small ? 5 : 7;
    int ws = w * sc, hs = h * sc;
    float step = ((float)ws + gap_px) / r * 57.29578f;
    float hw = (float)ws * 0.5f, hh = (float)hs * 0.5f;
    float inv_sc = 1.0f / (float)sc;
    float ext = (float)(ws + hs) * 0.5f + 1.5f;
    for (int i = 0; i < n; i++) {
        char ch = s[i];
        if (ch == ' ') {
            continue;
        }
        const uint8_t *rows = small ? f3_rows(ch) : f5_rows(ch);
        if (!rows) {
            continue;
        }
        float ang = ang_c + ((float)i - (float)(n - 1) * 0.5f) * step;
        float a = ang * (CF_PI / 180.0f);
        float sa = sinf(a), ca = cosf(a);
        float cx = ocx + sa * r, cy = ocy - ca * r;
        int x0 = (int)floorf(cx - ext), x1 = (int)ceilf(cx + ext);
        int y0 = (int)floorf(cy - ext), y1 = (int)ceilf(cy + ext);
        if (x0 < 0) {
            x0 = 0;
        }
        if (x1 > CF_W - 1) {
            x1 = CF_W - 1;
        }
        if (y0 < 0) {
            y0 = 0;
        }
        if (y1 > CF_H - 1) {
            y1 = CF_H - 1;
        }
        for (int pass = shadow ? 0 : 1; pass < 2; pass++) {
            uint16_t pc = pass == 0 ? shcol : col;
            float ox = pass == 0 ? 1.0f : 0.0f;
            float oy = pass == 0 ? 1.0f : 0.0f;
            for (int py = y0; py <= y1; py++) {
                uint16_t *row = &buf[(size_t)py * CF_W];
                for (int px = x0; px <= x1; px++) {
                    int cov = 0;
                    for (int k = 0; k < 4; k++) {
                        float fx = (float)px + ((k & 1) ? 0.75f : 0.25f) - ox - cx;
                        float fy = (float)py + ((k & 2) ? 0.75f : 0.25f) - oy - cy;
                        float lx = fx * ca + fy * sa + hw;
                        float ly = -fx * sa + fy * ca + hh;
                        if (lx >= 0.0f && lx < (float)ws && ly >= 0.0f && ly < (float)hs) {
                            int cxi = (int)(lx * inv_sc);
                            int ry = (int)(ly * inv_sc);
                            if (rows[ry] & (1u << (w - 1 - cxi))) {
                                cov += 64;
                            }
                        }
                    }
                    if (cov > 0) {
                        bl_px(&row[px], pc, cov);
                    }
                }
            }
        }
    }
}

/* 径向渐变圆盘：中心 c_in → 边缘 c_out（线性化 AA 同 fill_disc） */
static void mrg_grad_disc(uint16_t *buf, float cx, float cy, float r, uint16_t c_out, uint16_t c_in)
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
    float r2 = r * r;
    float inv2r = fast_rcp(2.0f * r), invr = fast_rcp(r);
    for (int y = y0; y <= y1; y++) {
        float dy = (float)y + 0.5f - cy;
        float dy2 = dy * dy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        float dx = (float)x0 + 0.5f - cx;
        for (int x = x0; x <= x1; x++, dx += 1.0f) {
            float d2 = dx * dx + dy2;
            float cov = (r2 - d2) * inv2r + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            float d = fast_sqrt(d2);
            uint16_t c = mix565(c_in, c_out, (int)(clampf(d * invr, 0.0f, 1.0f) * 256.0f));
            int al = cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f);
            bl_px(&row[x], c, al);
        }
    }
}

/* 6 点小盘底色：上灰蓝、下酒红的混合渐变（与预览 bake_mrg 的 sub6 同式） */
static void mrg_sub6_disc(uint16_t *buf, float cx, float cy, float r)
{
    const uint16_t b0 = rgb565(58, 58, 70), b1 = rgb565(26, 26, 34);
    const uint16_t r0 = rgb565(64, 28, 32), r1 = rgb565(106, 44, 46);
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
    float r2 = r * r;
    float inv2r = fast_rcp(2.0f * r), invr = fast_rcp(r);
    for (int y = y0; y <= y1; y++) {
        float dy = (float)y + 0.5f - cy;
        float dy2 = dy * dy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        int tb = (int)(clampf((dy + 30.0f) / 60.0f, 0.0f, 1.0f) * 256.0f);
        uint16_t base = mix565(b0, b1, tb);
        float tdy = clampf((dy + 4.0f) / 22.0f, 0.0f, 1.0f);
        float dx = (float)x0 + 0.5f - cx;
        for (int x = x0; x <= x1; x++, dx += 1.0f) {
            float d2 = dx * dx + dy2;
            float cov = (r2 - d2) * inv2r + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            float d = fast_sqrt(d2);
            uint16_t red = mix565(r0, r1, (int)(clampf(d * invr, 0.0f, 1.0f) * 256.0f));
            float t = tdy * clampf(d / 24.0f, 0.0f, 1.0f);
            uint16_t c = mix565(base, red, (int)(t * 256.0f));
            int al = cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f);
            bl_px(&row[x], c, al);
        }
    }
}

/* 世界时间盘的经纬网地球（正交投影：经线椭圆弧 + 纬线水平线，左上受光） */
static void mrg_globe(uint16_t *buf, float cx, float cy, float R)
{
    static const float lons[5] = {-0.8660254f, -0.5f, 0.0f, 0.5f, 0.8660254f};
    static const float lats[5] = {-0.7660444f, -0.4226183f, 0.0f, 0.4226183f, 0.7660444f};
    const uint16_t c_dark = rgb565(16, 20, 26), c_lit = rgb565(104, 110, 114), c_line = rgb565(182, 188, 192);
    float rmax = R + 0.5f;
    int x0 = (int)floorf(cx - rmax), x1 = (int)ceilf(cx + rmax);
    int y0 = (int)floorf(cy - rmax), y1 = (int)ceilf(cy + rmax);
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
    float invR = fast_rcp(R);
    for (int y = y0; y <= y1; y++) {
        float dy = (float)y + 0.5f - cy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            float dx = (float)x + 0.5f - cx;
            float d = fast_sqrt(dx * dx + dy * dy);
            float cov = R - d + 0.5f;
            if (cov <= 0.0f) {
                continue;
            }
            if (cov > 1.0f) {
                cov = 1.0f;
            }
            float u = dx * invR, v = dy * invR;
            float lit = clampf(0.62f - 0.50f * (u * 0.5f + v * 0.8f), 0.0f, 1.0f);
            uint16_t c = mix565(c_dark, c_lit, (int)(lit * 256.0f));
            bool line = false;
            float sv = fast_sqrt(1.0f - v * v);
            float den = sv > 0.40f ? sv : 0.40f;
            for (int k = 0; k < 5; k++) {
                if (fabsf(u - lons[k] * sv) < 0.055f / den) {
                    line = true;
                    break;
                }
            }
            if (!line) {
                for (int k = 0; k < 5; k++) {
                    if (fabsf(v - lats[k]) < 0.055f) {
                        line = true;
                        break;
                    }
                }
            }
            if (line) {
                c = mix565(c, c_line, 205);
            }
            if (d > R - 1.4f) {
                c = mul565(c, 128);
            }
            bl_px(&row[x], c, (int)(cov * 256.0f + 0.5f));
        }
    }
}

/* 小盘刻度线（极坐标胶囊） */
static void mrg_tick(uint16_t *buf, float cx, float cy, float ang, float r0, float r1, float hw, uint16_t col, int a)
{
    float rad = ang * (CF_PI / 180.0f);
    float ux = sinf(rad), uy = -cosf(rad);
    capsule(buf, cx + ux * r0, cy + uy * r0, cx + ux * r1, cy + uy * r1, hw, hw, col, a);
}

/* 红框夜光时标：红框胶囊 + 白色夜光条 + 淡绿芯；off>0 时画居中的双条 */
static void mrg_marker(uint16_t *buf, float ang, float r0, float r1, float off)
{
    float a = ang * (CF_PI / 180.0f);
    float px = cosf(a), py = sinf(a);
    int n = off > 0.0f ? 2 : 1;
    pt_t a0 = polar(ang, r0), a1 = polar(ang, r1);
    pt_t w0 = polar(ang, r0 + 3.6f), w1 = polar(ang, r1 - 3.0f);
    for (int k = 0; k < n; k++) {
        float sg = off > 0.0f ? (k == 0 ? -1.0f : 1.0f) : 0.0f;
        float ox = px * off * sg, oy = py * off * sg;
        capsule(buf, a0.x + ox, a0.y + oy, a1.x + ox, a1.y + oy, 4.6f, 4.6f, rgb565(200, 30, 38), 256);
        capsule(buf, w0.x + ox, w0.y + oy, w1.x + ox, w1.y + oy, 2.9f, 2.9f, rgb565(238, 240, 238), 256);
        capsule(buf, w0.x + ox, w0.y + oy, w1.x + ox, w1.y + oy, 1.2f, 1.2f, rgb565(216, 226, 198), 230);
    }
}

static void bake_mrg(uint16_t *bg, int year, int mon, int mday, bool valid)
{
    init_shared_tables();
    /* ---- 1) 主扫描：紫壳外圈 / 拉丝表圈 / rehaut / 盘面 ---- */
    for (int y = 0; y < CF_H; y++) {
        int dy2 = 2 * y - 359;
        if (dy2 > 342 || dy2 < -342) {
            continue;
        }
        float dy = (float)dy2 * 0.5f;
        int dy4 = dy2 * dy2;
        uint16_t *row = &bg[(size_t)y * CF_W];
        for (int x = 0; x < CF_W; x++) {
            int dx2 = 2 * x - 359;
            if (dx2 > 342 || dx2 < -342) {
                continue;
            }
            int r4 = dx2 * dx2 + dy4;
            if (r4 > 116964) {
                continue; /* d > 171 */
            }
            float dx = (float)dx2 * 0.5f;
            if (r4 >= 112896) { /* d >= 168：深紫钛壳外圈 168..170.6 */
                float d = fast_sqrt((float)r4) * 0.5f;
                float cv = MRG_VIO - d + 0.5f;
                if (cv <= 0.0f) {
                    continue;
                }
                if (cv > 1.0f) {
                    cv = 1.0f;
                }
                float t = clampf((-dx * 0.55f - dy * 0.835f) / 184.8f + 0.5f, 0.0f, 1.0f);
                uint16_t c = mix565(rgb565(122, 74, 138), rgb565(42, 22, 52), (int)(t * 256.0f));
                int k256 = 256 + (int)(25.6f * fast_sin(1.3f * dx + 0.7f * dy)) +
                           (int)(15.36f * fast_sin(0.5f * dx - 1.9f * dy));
                c = mul565(c, k256);
                bl_px(&row[x], c, (int)(cv * 256.0f + 0.5f));
            } else if (r4 >= 68644) { /* d ∈ [131,168)：Cobarion 拉丝表圈 */
                float d = fast_sqrt((float)r4) * 0.5f;
                float t = clampf((dx * 0.60f + dy * 0.80f) / 184.8f + 0.5f, 0.0f, 1.0f);
                uint16_t c = mix565(rgb565(128, 132, 136), rgb565(50, 54, 60), (int)(t * 256.0f));
                int k256 = 256 + (int)(11.52f * fast_sin(0.55f * dx - 0.35f * dy)) +
                           (int)(5.12f * fast_sin(1.7f * dx + 0.7f));
                c = mul565(c, k256);
                if (d < 137.2f) { /* 内缘三日月镜面切面 */
                    float tb = clampf((d - MRG_IN) / 6.2f, 0.0f, 1.0f);
                    c = mix565(rgb565(206, 210, 214), rgb565(138, 143, 148), (int)(tb * 256.0f));
                } else if (d < 138.6f) {
                    c = rgb565(36, 38, 42);
                } else if (d < 141.0f) {
                    c = mul565(c, 220);
                }
                if (d > 165.0f) { /* 外缘倒角高光 */
                    float lit = clampf((dx * 0.60f + dy * 0.80f) / 168.0f * 0.5f + 0.5f, 0.0f, 1.0f);
                    int add = (int)(12.0f + 16.0f * lit);
                    c = add565(c, add, add, add + 1);
                }
                row[x] = c;
            } else if (r4 >= 55696) { /* d ∈ [118,131)：rehaut 黑环带 */
                float d = fast_sqrt((float)r4) * 0.5f;
                float t = (d - MRG_DIAL) / (MRG_IN - MRG_DIAL);
                float light = clampf(0.5f + (dx * (-0.55f) + dy * (-0.835f)) / 240.0f, 0.0f, 1.0f);
                uint16_t c = mix565(rgb565(8, 9, 12), rgb565(44, 48, 56), (int)(light * 256.0f));
                c = mul565(c, (int)(256.0f * (0.75f + 0.35f * t)));
                if (d < MRG_DIAL + 1.2f) {
                    c = mul565(c, 115);
                }
                row[x] = c;
            } else { /* 盘面：蓝黑径向渐变 + 细微同心纹 */
                float d = fast_sqrt((float)r4) * 0.5f;
                uint16_t c = mix565(rgb565(44, 48, 62), rgb565(17, 19, 29),
                                    (int)(clampf(d / MRG_DIAL, 0.0f, 1.0f) * 256.0f));
                c = mul565(c, 256 + (int)(3.07f * fast_sin(d * 2.2f)));
                row[x] = c;
            }
        }
    }

    /* ---- 2) rehaut 分钟刻度 + 功能小标 ---- */
    for (int k = 1; k < 60; k++) {
        if (k % 30 == 0) {
            continue;
        }
        if (k % 5 == 0) {
            mrg_tick(bg, 180.0f, 180.0f, (float)k * 6.0f, 122.0f, 129.6f, 1.0f, rgb565(200, 204, 210), 235);
        } else {
            mrg_tick(bg, 180.0f, 180.0f, (float)k * 6.0f, 125.0f, 129.6f, 0.62f, rgb565(188, 192, 198), 184);
        }
    }
    {
        static const struct {
            const char *s;
            float a, r;
        } labs[] = {
            {"C", -20.0f, 123.5f},   {"TIME", 17.5f, 122.5f}, {"M", 30.5f, 123.5f},  {"H", 40.0f, 122.0f},
            {"L", -33.0f, 123.5f},   {"R", -41.5f, 123.0f},   {"OFF", -136.0f, 122.0f}, {"ON", -159.0f, 121.5f},
            {"NO", 162.5f, 121.5f},  {"YES", 137.5f, 122.0f},
        };
        for (int i = 0; i < (int)(sizeof(labs) / sizeof(labs[0])); i++) {
            mrg_arc_text(bg, labs[i].s, labs[i].a, labs[i].r, 1, rgb565(208, 211, 216), true, 2.0f, false, 0, 180.0f,
                         180.0f);
        }
    }

    /* ---- 3) 12 点 24 小时小盘 ---- */
    {
        const float x = MRG_P24X, y = MRG_P24Y;
        fill_ring(bg, x, y, 35.2f, 36.2f, rgb565(156, 128, 62), 243); /* 金细圈 */
        fill_ring(bg, x, y, 30.0f, 35.2f, rgb565(192, 30, 38), 256);  /* 红环 */
        fill_ring(bg, x, y, 31.4f, 32.6f, rgb565(212, 38, 46), 190);  /* 内亮 */
        fill_ring(bg, x, y, 33.4f, 35.2f, rgb565(150, 20, 28), 170);  /* 外暗 */
        fill_ring(bg, x, y, 29.3f, 30.4f, rgb565(90, 16, 22), 243);
        mrg_grad_disc(bg, x, y, 29.6f, rgb565(26, 28, 36), rgb565(84, 88, 102));
        for (int k = 0; k < 12; k++) {
            if (k == 0 || k == 6) {
                continue;
            }
            if (k % 3 == 0) {
                mrg_tick(bg, x, y, (float)k * 30.0f, 23.0f, 28.4f, 1.0f, rgb565(232, 234, 238), 243);
            } else {
                mrg_tick(bg, x, y, (float)k * 30.0f, 24.0f, 28.4f, 0.65f, rgb565(214, 216, 220), 218);
            }
        }
        mrg_text3(bg, x, y - 18.5f, "24", 1, rgb565(238, 240, 243), 2, false, 0);
        mrg_text3(bg, x, y + 20.5f, "12", 2, rgb565(234, 236, 240), 2, false, 0);
    }

    /* ---- 4) 8 点世界时间小盘（星期 / LMH 红环 + 地球 + LAT./STD/DST） ---- */
    {
        const float x = MRG_PWTX, y = MRG_PWTY;
        fill_ring(bg, x, y, 39.2f, 40.2f, rgb565(156, 128, 62), 243);
        fill_ring(bg, x, y, 30.6f, 39.2f, rgb565(196, 30, 38), 256);
        fill_ring(bg, x, y, 32.0f, 33.4f, rgb565(214, 38, 46), 180);
        fill_ring(bg, x, y, 37.0f, 39.2f, rgb565(146, 20, 28), 180);
        fill_ring(bg, x, y, 29.8f, 30.8f, rgb565(70, 14, 18), 243);
        mrg_grad_disc(bg, x, y, 30.2f, rgb565(14, 16, 22), rgb565(46, 50, 60));
        mrg_globe(bg, x - 6.0f, y + 4.0f, 22.0f);
        mrg_arc_text(bg, "SMTWTFS", -8.0f, 34.9f, 1, rgb565(240, 240, 240), true, 2.8f, false, 0, x, y);
        mrg_arc_text(bg, "LMH", -115.0f, 34.9f, 1, rgb565(240, 240, 240), true, 4.0f, false, 0, x, y);
        mrg_text5(bg, x, y - 20.0f, "N", 1, rgb565(240, 242, 244), 1, false, 0);
        mrg_text3(bg, x + 16.0f, y - 10.5f, "LAT.", 1, rgb565(226, 230, 234), 1, false, 0);
        mrg_text3(bg, x - 18.0f, y + 15.0f, "PM", 1, rgb565(216, 220, 226), 1, false, 0);
        mrg_text3(bg, x - 1.0f, y + 24.0f, "AT", 1, rgb565(216, 220, 226), 1, false, 0);
        mrg_text3(bg, x + 13.0f, y + 14.5f, "STD", 1, rgb565(216, 220, 226), 1, false, 0);
        mrg_text3(bg, x + 20.5f, y + 5.5f, "DST", 1, rgb565(216, 220, 226), 1, false, 0);
    }

    /* ---- 5) 6 点世界时间 12 小时小盘 ---- */
    {
        const float x = MRG_P6X, y = MRG_P6Y;
        fill_ring(bg, x, y, 39.2f, 40.2f, rgb565(156, 128, 62), 243);
        fill_ring(bg, x, y, 31.6f, 39.2f, rgb565(196, 30, 38), 256);
        fill_ring(bg, x, y, 33.2f, 34.6f, rgb565(214, 38, 46), 180);
        fill_ring(bg, x, y, 37.2f, 39.2f, rgb565(146, 20, 28), 180);
        fill_ring(bg, x, y, 30.4f, 31.6f, rgb565(176, 154, 66), 243); /* 金内环 */
        mrg_sub6_disc(bg, x, y, 30.4f);
        for (int k = 0; k < 12; k++) {
            if (k == 0 || k == 6) {
                continue;
            }
            if (k % 3 == 0) {
                mrg_tick(bg, x, y, (float)k * 30.0f, 23.5f, 28.8f, 1.0f, rgb565(232, 234, 238), 243);
            } else {
                mrg_tick(bg, x, y, (float)k * 30.0f, 24.5f, 28.8f, 0.65f, rgb565(214, 216, 220), 218);
            }
        }
        mrg_text3(bg, x, y - 20.0f, "12", 2, rgb565(236, 238, 242), 2, false, 0);
        mrg_text3(bg, x, y + 20.0f, "6", 2, rgb565(236, 238, 242), 2, false, 0);
    }
    /* P / A（世界时间上下午指示）位于 8 点与 6 点小盘之间 */
    mrg_text3(bg, 134.0f, 228.0f, "P", 2, rgb565(208, 211, 216), 2, false, 0);
    mrg_text3(bg, 150.0f, 228.0f, "A", 2, rgb565(208, 211, 216), 2, false, 0);

    /* ---- 6) 红框夜光时标（3 点让位 LCD，8 点让位世界时间盘，其余短条让位） ---- */
    mrg_marker(bg, 0.0f, 78.0f, 121.8f, 7.6f);
    for (int h = 1; h < 12; h++) {
        if (h == 3 || h == 8) {
            continue;
        }
        float r0 = 78.0f;
        if (h == 6) {
            r0 = 104.0f;
        } else if (h == 5) {
            r0 = 88.0f;
        } else if (h == 9) {
            r0 = 111.0f;
        } else if (h == 4) {
            r0 = 106.0f;
        }
        mrg_marker(bg, (float)h * 30.0f, r0, 121.8f, 0.0f);
    }

    /* ---- 7) 3 点位红框 LCD：星期 / NYC / CHI ---- */
    {
        const int ccx = (int)MRG_LCDX, ccy = (int)MRG_LCDY;
        for (int y = ccy - 32; y <= ccy + 32; y++) {
            int ay8 = 8 * y + 4 - 8 * ccy;
            if (ay8 < 0) {
                ay8 = -ay8;
            }
            uint16_t *row = &bg[(size_t)y * CF_W];
            float dy = (float)y + 0.5f - MRG_LCDY;
            for (int x = ccx - 20; x <= ccx + 20; x++) {
                int ax8 = 8 * x + 4 - 8 * ccx;
                if (ax8 < 0) {
                    ax8 = -ax8;
                }
                int so = rrect_wh_s8(ax8, ay8, 148, 244, 40); /* 18.5 x 30.5 cr 5.0 */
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
                if (so > -13) { /* 外暗边 1.6px */
                    bl_px(&row[x], rgb565(40, 8, 12), cvo);
                    continue;
                }
                int s1 = rrect_wh_s8(ax8, ay8, 136, 232, 34); /* 红框 17.0 x 29.0 cr 4.2 */
                if (s1 > -3) {
                    int t256 = (int)(clampf((dy + 30.0f) / 60.0f, 0.0f, 1.0f) * 256.0f);
                    bl_px(&row[x], mix565(rgb565(216, 40, 48), rgb565(140, 18, 26), t256), cvo);
                    continue;
                }
                int si = rrect_wh_s8(ax8, ay8, 107, 203, 21); /* 内窗 13.4 x 25.4 cr 2.6 */
                if (si < 3) {
                    int t256 = (int)(clampf((dy + 26.0f) / 52.0f, 0.0f, 1.0f) * 256.0f);
                    bl_px(&row[x], mix565(rgb565(10, 15, 13), rgb565(24, 32, 27), t256), cvo);
                }
            }
        }
        static const char *const k_wd[7] = {"MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"};
        const char *wd = "---";
        if (valid && mday >= 1 && mday <= 31) {
            static const int t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
            int yy = year > 0 ? year : 2000;
            int mm = (mon >= 1 && mon <= 12) ? mon : 1;
            int w = (yy + yy / 4 - yy / 100 + yy / 400 + t[mm - 1] + mday) % 7; /* 0=Sun */
            wd = k_wd[(w + 6) % 7];
        }
        mrg_text5(bg, MRG_LCDX, MRG_LCDY - 16.0f, wd, 1, rgb565(110, 138, 120), 1, false, 0);
        mrg_text3(bg, MRG_LCDX, MRG_LCDY, "NYC", 2, rgb565(230, 240, 232), 2, true, rgb565(6, 10, 8));
        mrg_text3(bg, MRG_LCDX, MRG_LCDY + 15.0f, "CHI", 2, rgb565(230, 240, 232), 2, true, rgb565(6, 10, 8));
    }

    /* ---- 7b) 4 点位菱形日期窗（黑底白字，旋转 45° 方窗） ---- */
    {
        const int dcx = (int)MRG_DATE_X, dcy = (int)MRG_DATE_Y;
        for (int y = dcy - 22; y <= dcy + 22; y++) {
            uint16_t *row = &bg[(size_t)y * CF_W];
            float dy = (float)y + 0.5f - MRG_DATE_Y;
            for (int x = dcx - 22; x <= dcx + 22; x++) {
                float dx = (float)x + 0.5f - MRG_DATE_X;
                float a = fabsf(dx) + fabsf(dy);
                if (a > 20.5f) {
                    continue;
                }
                float cov = 0.5f - (a - 20.0f) * 0.70710678f;
                if (cov <= 0.0f) {
                    continue;
                }
                if (cov > 1.0f) {
                    cov = 1.0f;
                }
                uint16_t c;
                if (a > 17.6f) {
                    c = mix565(rgb565(62, 66, 74), rgb565(26, 28, 32),
                               (int)(clampf((a - 17.6f) / 2.4f, 0.0f, 1.0f) * 256.0f));
                } else {
                    c = mix565(rgb565(22, 25, 29), rgb565(8, 9, 12),
                               (int)(clampf(a / 17.6f, 0.0f, 1.0f) * 256.0f));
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
        mrg_text5(bg, MRG_DATE_X, MRG_DATE_Y, dt, 2, rgb565(236, 238, 242), 1, false, 0);
    }

    /* ---- 8) 中央红字 MR-G / CASIO ---- */
    mrg_text5(bg, 232.0f, 175.5f, "MR-G", 2, rgb565(208, 34, 42), 2, true, rgb565(14, 12, 16));
    mrg_text3(bg, 232.0f, 190.5f, "CASIO", 2, rgb565(230, 232, 236), 2, true, rgb565(10, 10, 14));

    /* ---- 9) 表圈：4 颗十字螺丝 + G-SHOCK / MR-G 刻字 ---- */
    for (int k = 0; k < 4; k++) {
        float ang = 45.0f + (float)k * 90.0f;
        pt_t sc = polar(ang, 155.0f);
        fill_disc(bg, sc.x, sc.y, 10.0f, rgb565(22, 24, 28), 256);
        mrg_grad_disc(bg, sc.x, sc.y, 8.7f, rgb565(72, 76, 82), rgb565(176, 181, 186));
        float a = (ang + 45.0f) * (CF_PI / 180.0f);
        float ux = cosf(a), uy = sinf(a);
        capsule(bg, sc.x - ux * 6.2f, sc.y - uy * 6.2f, sc.x + ux * 6.2f, sc.y + uy * 6.2f, 1.8f, 1.8f,
                rgb565(46, 48, 52), 256);
        capsule(bg, sc.x - ux * 6.0f + 0.6f, sc.y - uy * 6.0f + 0.6f, sc.x + ux * 6.0f + 0.6f,
                sc.y + uy * 6.0f + 0.6f, 0.6f, 0.6f, rgb565(132, 136, 142), 128);
    }
    mrg_arc_text(bg, "G-SHOCK", 0.0f, 150.0f, 3, rgb565(218, 222, 226), false, 3.0f, true, rgb565(26, 28, 32), 180.0f,
                 180.0f);
    mrg_text5(bg, 180.0f, 331.0f, "MR-G", 3, rgb565(212, 216, 220), 7, true, rgb565(26, 28, 32));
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

/* MR-G 小盘指针（锥形胶囊 + 标脏） */
static void mrg_sub_hand(float sx, float sy, float ang, float tip, float back, float w0, float w1, uint16_t col)
{
    float a = ang * (CF_PI / 180.0f);
    float ux = sinf(a), uy = -cosf(a);
    float x0 = sx - ux * back, y0 = sy - uy * back;
    float x1 = sx + ux * tip, y1 = sy + uy * tip;
    capsule(ts_fb, x0, y0, x1, y1, w0, w1, col, 256);
    dirty_seg(x0, y0, x1, y1, w0 + 2.0f);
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
        /* MR-G 月山：三个小盘针先画（主针掠过其上），再画银色红芯剑针 + 红秒针 */
        const uint16_t steel = rgb565(212, 216, 220);
        const uint16_t red = rgb565(208, 34, 42);
        const uint16_t white = rgb565(234, 236, 240);
        float a24 = (((float)(hh % 24) + (float)mm / 60.0f) / 24.0f) * 360.0f;
        mrg_sub_hand(MRG_P24X, MRG_P24Y, a24, 24.0f, 5.0f, 1.7f, 0.6f, white);
        /* 世界时间 = 纽约 UTC-5（本地 UTC+8 → 减 13 小时） */
        int wh = (hh + 11) % 24;
        float awh = ((float)(wh % 12) + ((float)mm + (float)ss / 60.0f) / 60.0f) * 30.0f;
        float awm = ((float)mm + (float)ss / 60.0f) * 6.0f;
        mrg_sub_hand(MRG_PWTX, MRG_PWTY, awm, 24.5f, 5.0f, 1.1f, 0.45f, white);
        mrg_sub_hand(MRG_PWTX, MRG_PWTY, awh, 15.5f, 4.0f, 1.6f, 0.6f, red);
        mrg_sub_hand(MRG_P6X, MRG_P6Y, awh, 25.5f, 5.0f, 1.7f, 0.6f, white);
        const float hx[3] = {MRG_P24X, MRG_PWTX, MRG_P6X};
        const float hy[3] = {MRG_P24Y, MRG_PWTY, MRG_P6Y};
        for (int i = 0; i < 3; i++) {
            fill_disc(ts_fb, hx[i], hy[i], 2.7f, rgb565(198, 202, 206), 256);
            fill_disc(ts_fb, hx[i], hy[i], 1.2f, rgb565(54, 58, 64), 256);
            dirty_disc(hx[i], hy[i], 3.6f);
        }
        hand_caps(ah, 14.0f, 66.0f, 5.4f, 2.2f, steel, true, 1.7f, 6.0f, 56.0f, red, 7.2f);
        hand_caps(am, 17.0f, 108.0f, 4.2f, 1.7f, steel, true, 1.3f, 6.0f, 98.0f, red, 5.8f);
        hand_caps(as, 26.0f, 110.0f, 0.8f, 0.8f, red, false, 0.0f, 0.0f, 0.0f, 0, 2.6f);
        fill_disc(ts_fb, CF_CX, CF_CY, 5.6f, steel, 256);
        fill_disc(ts_fb, CF_CX, CF_CY, 2.6f, red, 256);
        dirty_disc(CF_CX, CF_CY, 6.6f);
    }
}
