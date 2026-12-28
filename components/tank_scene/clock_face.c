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
 *  - 12 点 24h 小盘（r30，深红环 + 12 条棒状刻度 + 24/12）、8 点世界时间盘（r34.5，红环白字 SMTWTFS/LMH
 *    + 经纬网地球）、6 点世界时间 12h 小盘（r34.5，红环 + 12 条棒状刻度 + 12/6）；
 *  - 3 点红框 LCD（星期 + NYC/CHI）、4 点菱形日期窗、红框夜光时标、红字 MR-G / CASIO；
 *  - 矢量描边字库（sf_*）替代点阵字；动态指针：分面银色剑针 + 白夜光芯 + 红秒针 + 小盘针。
 *  小盘/表圈/时标都用单遍 SDF 混合（无重复叠色），烘焙耗时比旧版明显下降。
 */
#define MRG_CASE 170.8f
#define MRG_A 153.5f
#define MRG_GUN 158.5f
#define MRG_CRY 126.0f
#define MRG_DIAL 115.0f
#define MRG_BEV 133.5f
#define MRG_P24X 180.0f
#define MRG_P24Y 133.0f
#define MRG_R24 30.0f
#define MRG_PWTX 117.5f
#define MRG_PWTY 188.0f
#define MRG_RWT 34.5f
#define MRG_P6X 180.0f
#define MRG_P6Y 238.0f
#define MRG_R6 34.5f
#define MRG_LCDX 270.0f
#define MRG_LCDY 180.0f
#define MRG_DATE_X 244.0f
#define MRG_DATE_Y 219.0f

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
    {0.0000f, 0.0000f}, {0.0000f, 0.7000f}, {0.3143f, 1.0000f}, {0.3143f, 1.0000f},
    {0.6286f, 0.7000f}, {0.6286f, 0.0000f}, {0.0714f, 0.3571f}, {0.5571f, 0.3571f},
    {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.0286f, 1.0000f}, {0.2857f, 1.0000f},
    {0.3696f, 0.9878f}, {0.4453f, 0.9523f}, {0.5053f, 0.8969f}, {0.5439f, 0.8273f},
    {0.5571f, 0.7500f}, {0.5439f, 0.6727f}, {0.5053f, 0.6031f}, {0.4453f, 0.5477f},
    {0.3696f, 0.5122f}, {0.2857f, 0.5000f}, {0.0286f, 0.5000f}, {0.0286f, 0.5000f},
    {0.2929f, 0.5143f}, {0.3834f, 0.5017f}, {0.4650f, 0.4652f}, {0.5298f, 0.4083f},
    {0.5714f, 0.3366f}, {0.5857f, 0.2571f}, {0.5714f, 0.1777f}, {0.5298f, 0.1060f},
    {0.4650f, 0.0491f}, {0.3834f, 0.0126f}, {0.2929f, 0.0000f}, {0.0286f, 0.0000f},
    {0.5487f, 0.8536f}, {0.4729f, 0.9410f}, {0.3841f, 0.9904f}, {0.2899f, 0.9976f},
    {0.1984f, 0.9619f}, {0.1175f, 0.8865f}, {0.0542f, 0.7778f}, {0.0138f, 0.6451f},
    {0.0000f, 0.5000f}, {0.0138f, 0.3549f}, {0.0542f, 0.2222f}, {0.1175f, 0.1135f},
    {0.1984f, 0.0381f}, {0.2899f, 0.0024f}, {0.3841f, 0.0096f}, {0.4729f, 0.0590f},
    {0.5487f, 0.1464f}, {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.0429f, 1.0000f},
    {0.1429f, 1.0000f}, {0.2446f, 0.9875f}, {0.3412f, 0.9505f}, {0.4279f, 0.8909f},
    {0.5003f, 0.8117f}, {0.5547f, 0.7169f}, {0.5885f, 0.6113f}, {0.6000f, 0.5000f},
    {0.5885f, 0.3887f}, {0.5547f, 0.2831f}, {0.5003f, 0.1883f}, {0.4279f, 0.1091f},
    {0.3412f, 0.0495f}, {0.2446f, 0.0125f}, {0.1429f, 0.0000f}, {0.0429f, 0.0000f},
    {0.5571f, 0.0000f}, {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.5571f, 1.0000f},
    {0.0000f, 0.5071f}, {0.4571f, 0.5071f}, {0.5429f, 1.0000f}, {0.0000f, 1.0000f},
    {0.0000f, 0.0000f}, {0.0000f, 0.5071f}, {0.4429f, 0.5071f}, {0.5246f, 0.8716f},
    {0.4346f, 0.9619f}, {0.3307f, 0.9993f}, {0.2250f, 0.9794f}, {0.1296f, 0.9045f},
    {0.0553f, 0.7832f}, {0.0107f, 0.6294f}, {0.0010f, 0.4608f}, {0.0272f, 0.2966f},
    {0.0863f, 0.1558f}, {0.1716f, 0.0545f}, {0.2733f, 0.0043f}, {0.3796f, 0.0109f},
    {0.4785f, 0.0737f}, {0.5585f, 0.1853f}, {0.6105f, 0.3331f}, {0.6286f, 0.5000f},
    {0.6286f, 0.5000f}, {0.3714f, 0.5000f}, {0.0000f, 0.0000f}, {0.0000f, 1.0000f},
    {0.6000f, 0.0000f}, {0.6000f, 1.0000f}, {0.0000f, 0.5071f}, {0.6000f, 0.5071f},
    {0.0714f, 0.0000f}, {0.0714f, 1.0000f}, {0.4857f, 1.0000f}, {0.4857f, 0.2714f},
    {0.4857f, 0.2714f}, {0.4738f, 0.1876f}, {0.4393f, 0.1119f}, {0.3856f, 0.0518f},
    {0.3179f, 0.0133f}, {0.2429f, 0.0000f}, {0.1678f, 0.0133f}, {0.1001f, 0.0518f},
    {0.0464f, 0.1119f}, {0.0119f, 0.1876f}, {0.0000f, 0.2714f}, {0.0000f, 0.0000f},
    {0.0000f, 1.0000f}, {0.6000f, 1.0000f}, {0.0000f, 0.4286f}, {0.2286f, 0.5857f},
    {0.6000f, 0.0000f}, {0.0000f, 1.0000f}, {0.0000f, 0.0000f}, {0.5143f, 0.0000f},
    {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.3714f, 0.2000f}, {0.7429f, 1.0000f},
    {0.7429f, 0.0000f}, {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.6000f, 0.0000f},
    {0.6000f, 1.0000f}, {0.6286f, 0.5000f}, {0.6096f, 0.6710f}, {0.5550f, 0.8214f},
    {0.4714f, 0.9330f}, {0.3689f, 0.9924f}, {0.2597f, 0.9924f}, {0.1571f, 0.9330f},
    {0.0735f, 0.8214f}, {0.0190f, 0.6710f}, {0.0000f, 0.5000f}, {0.0190f, 0.3290f},
    {0.0735f, 0.1786f}, {0.1571f, 0.0670f}, {0.2597f, 0.0076f}, {0.3689f, 0.0076f},
    {0.4714f, 0.0670f}, {0.5550f, 0.1786f}, {0.6096f, 0.3290f}, {0.6286f, 0.5000f},
    {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.0286f, 1.0000f}, {0.2786f, 1.0000f},
    {0.3647f, 0.9871f}, {0.4423f, 0.9495f}, {0.5039f, 0.8911f}, {0.5435f, 0.8174f},
    {0.5571f, 0.7357f}, {0.5435f, 0.6540f}, {0.5039f, 0.5804f}, {0.4423f, 0.5219f},
    {0.3647f, 0.4844f}, {0.2786f, 0.4714f}, {0.0286f, 0.4714f}, {0.6286f, 0.5000f},
    {0.6096f, 0.6710f}, {0.5550f, 0.8214f}, {0.4714f, 0.9330f}, {0.3689f, 0.9924f},
    {0.2597f, 0.9924f}, {0.1571f, 0.9330f}, {0.0735f, 0.8214f}, {0.0190f, 0.6710f},
    {0.0000f, 0.5000f}, {0.0190f, 0.3290f}, {0.0735f, 0.1786f}, {0.1571f, 0.0670f},
    {0.2597f, 0.0076f}, {0.3689f, 0.0076f}, {0.4714f, 0.0670f}, {0.5550f, 0.1786f},
    {0.6096f, 0.3290f}, {0.6286f, 0.5000f}, {0.3714f, 0.2286f}, {0.6286f, -0.0143f},
    {0.0000f, 0.0000f}, {0.0000f, 1.0000f}, {0.0286f, 1.0000f}, {0.2786f, 1.0000f},
    {0.3647f, 0.9871f}, {0.4423f, 0.9495f}, {0.5039f, 0.8911f}, {0.5435f, 0.8174f},
    {0.5571f, 0.7357f}, {0.5435f, 0.6540f}, {0.5039f, 0.5804f}, {0.4423f, 0.5219f},
    {0.3647f, 0.4844f}, {0.2786f, 0.4714f}, {0.0286f, 0.4714f}, {0.2857f, 0.4714f},
    {0.6000f, 0.0000f}, {0.5598f, 0.8750f}, {0.4994f, 0.9368f}, {0.4188f, 0.9796f},
    {0.3261f, 0.9990f}, {0.2308f, 0.9933f}, {0.1425f, 0.9628f}, {0.0702f, 0.9107f},
    {0.0212f, 0.8423f}, {0.0005f, 0.7645f}, {0.0102f, 0.6853f}, {0.0494f, 0.6126f},
    {0.1139f, 0.5539f}, {0.1974f, 0.5151f}, {0.1974f, 0.4988f}, {0.1219f, 0.4640f},
    {0.0609f, 0.4124f}, {0.0194f, 0.3481f}, {0.0008f, 0.2764f}, {0.0067f, 0.2031f},
    {0.0365f, 0.1342f}, {0.0879f, 0.0753f}, {0.1565f, 0.0313f}, {0.2369f, 0.0058f},
    {0.3224f, 0.0007f}, {0.4061f, 0.0166f}, {0.4811f, 0.0522f}, {0.5414f, 0.1044f},
    {0.5819f, 0.1692f}, {0.0000f, 1.0000f}, {0.6000f, 1.0000f}, {0.3000f, 1.0000f},
    {0.3000f, 0.0000f}, {0.0000f, 1.0000f}, {0.0000f, 0.3286f}, {0.0000f, 0.3286f},
    {0.0147f, 0.2270f}, {0.0573f, 0.1354f}, {0.1237f, 0.0628f}, {0.2073f, 0.0161f},
    {0.3000f, 0.0000f}, {0.3927f, 0.0161f}, {0.4763f, 0.0628f}, {0.5427f, 0.1354f},
    {0.5853f, 0.2270f}, {0.6000f, 0.3286f}, {0.6000f, 1.0000f}, {0.0000f, 1.0000f},
    {0.3143f, 0.0000f}, {0.6286f, 1.0000f}, {0.0000f, 1.0000f}, {0.1643f, 0.0000f},
    {0.3857f, 0.7143f}, {0.6071f, 0.0000f}, {0.7714f, 1.0000f}, {0.0000f, 0.0000f},
    {0.6000f, 1.0000f}, {0.0000f, 1.0000f}, {0.6000f, 0.0000f}, {0.0000f, 1.0000f},
    {0.3143f, 0.4714f}, {0.6286f, 1.0000f}, {0.3143f, 0.4714f}, {0.3143f, 0.4714f},
    {0.3143f, 0.0000f}, {0.0000f, 1.0000f}, {0.6000f, 1.0000f}, {0.0000f, 0.0000f},
    {0.6000f, 0.0000f}, {0.6000f, 0.5000f}, {0.5819f, 0.6710f}, {0.5298f, 0.8214f},
    {0.4500f, 0.9330f}, {0.3521f, 0.9924f}, {0.2479f, 0.9924f}, {0.1500f, 0.9330f},
    {0.0702f, 0.8214f}, {0.0181f, 0.6710f}, {0.0000f, 0.5000f}, {0.0181f, 0.3290f},
    {0.0702f, 0.1786f}, {0.1500f, 0.0670f}, {0.2479f, 0.0076f}, {0.3521f, 0.0076f},
    {0.4500f, 0.0670f}, {0.5298f, 0.1786f}, {0.5819f, 0.3290f}, {0.6000f, 0.5000f},
    {0.1000f, 0.7714f}, {0.3000f, 1.0000f}, {0.3000f, 0.0000f}, {0.0571f, 0.0000f},
    {0.5143f, 0.0000f}, {0.0066f, 0.7963f}, {0.0368f, 0.8662f}, {0.0891f, 0.9257f},
    {0.1592f, 0.9699f}, {0.2410f, 0.9950f}, {0.3279f, 0.9989f}, {0.4124f, 0.9813f},
    {0.4874f, 0.9436f}, {0.5467f, 0.8891f}, {0.5853f, 0.8223f}, {0.5999f, 0.7488f},
    {0.5893f, 0.6749f}, {0.5544f, 0.6066f}, {0.0000f, 0.0000f}, {0.6000f, 0.0000f},
    {0.0464f, 0.8750f}, {0.1217f, 0.9483f}, {0.2242f, 0.9915f}, {0.3382f, 0.9979f},
    {0.4464f, 0.9665f}, {0.5323f, 0.9022f}, {0.5829f, 0.8147f}, {0.5904f, 0.7174f},
    {0.5536f, 0.6250f}, {0.4783f, 0.5517f}, {0.3758f, 0.5085f}, {0.3261f, 0.5276f},
    {0.4268f, 0.5038f}, {0.5121f, 0.4512f}, {0.5719f, 0.3760f}, {0.5989f, 0.2873f},
    {0.5898f, 0.1959f}, {0.5457f, 0.1127f}, {0.4721f, 0.0478f}, {0.3776f, 0.0090f},
    {0.2739f, 0.0010f}, {0.1732f, 0.0248f}, {0.0879f, 0.0774f}, {0.0281f, 0.1526f},
    {0.4429f, 0.0000f}, {0.4429f, 1.0000f}, {0.0000f, 0.3286f}, {0.6000f, 0.3286f},
    {0.5571f, 1.0000f}, {0.0500f, 1.0000f}, {0.0286f, 0.6214f}, {0.1714f, 0.6500f},
    {0.1208f, 0.6107f}, {0.2258f, 0.6629f}, {0.3406f, 0.6671f}, {0.4485f, 0.6227f},
    {0.5335f, 0.5362f}, {0.5832f, 0.4202f}, {0.5903f, 0.2919f}, {0.5537f, 0.1700f},
    {0.4789f, 0.0724f}, {0.3768f, 0.0134f}, {0.2624f, 0.0017f}, {0.1524f, 0.0391f},
    {0.0630f, 0.1199f}, {0.6000f, 0.3214f}, {0.5703f, 0.4609f}, {0.4870f, 0.5727f},
    {0.3668f, 0.6348f}, {0.2332f, 0.6348f}, {0.1130f, 0.5727f}, {0.0297f, 0.4609f},
    {0.0000f, 0.3214f}, {0.0297f, 0.1820f}, {0.1130f, 0.0701f}, {0.2332f, 0.0081f},
    {0.3668f, 0.0081f}, {0.4870f, 0.0701f}, {0.5703f, 0.1820f}, {0.6000f, 0.3214f},
    {0.0143f, 0.5000f}, {0.0225f, 0.6696f}, {0.0335f, 0.7301f}, {0.0557f, 0.7871f},
    {0.0883f, 0.8382f}, {0.1300f, 0.8816f}, {0.1791f, 0.9153f}, {0.2336f, 0.9381f},
    {0.2913f, 0.9491f}, {0.3500f, 0.9477f}, {0.4072f, 0.9341f}, {0.4607f, 0.9089f},
    {0.0000f, 1.0000f}, {0.6000f, 1.0000f}, {0.2429f, 0.0000f}, {0.5786f, 0.7500f},
    {0.5510f, 0.8585f}, {0.4737f, 0.9455f}, {0.3620f, 0.9937f}, {0.2380f, 0.9937f},
    {0.1263f, 0.9455f}, {0.0490f, 0.8585f}, {0.0214f, 0.7500f}, {0.0490f, 0.6415f},
    {0.1263f, 0.5545f}, {0.2380f, 0.5063f}, {0.3620f, 0.5063f}, {0.4737f, 0.5545f},
    {0.5510f, 0.6415f}, {0.5786f, 0.7500f}, {0.6000f, 0.2643f}, {0.5703f, 0.3790f},
    {0.4870f, 0.4709f}, {0.3668f, 0.5219f}, {0.2332f, 0.5219f}, {0.1130f, 0.4709f},
    {0.0297f, 0.3790f}, {0.0000f, 0.2643f}, {0.0297f, 0.1496f}, {0.1130f, 0.0577f},
    {0.2332f, 0.0066f}, {0.3668f, 0.0066f}, {0.4870f, 0.0577f}, {0.5703f, 0.1496f},
    {0.6000f, 0.2643f}, {0.6000f, 0.6786f}, {0.5703f, 0.8180f}, {0.4870f, 0.9299f},
    {0.3668f, 0.9919f}, {0.2332f, 0.9919f}, {0.1130f, 0.9299f}, {0.0297f, 0.8180f},
    {0.0000f, 0.6786f}, {0.0297f, 0.5391f}, {0.1130f, 0.4273f}, {0.2332f, 0.3652f},
    {0.3668f, 0.3652f}, {0.4870f, 0.4273f}, {0.5703f, 0.5391f}, {0.6000f, 0.6786f},
    {0.6000f, 0.5000f}, {0.5846f, 0.3833f}, {0.5836f, 0.3206f}, {0.5701f, 0.2595f},
    {0.5449f, 0.2026f}, {0.5090f, 0.1525f}, {0.4639f, 0.1114f}, {0.4116f, 0.0810f},
    {0.3545f, 0.0627f}, {0.2950f, 0.0572f}, {0.2357f, 0.0648f}, {0.1793f, 0.0853f},
    {0.0000f, 0.5143f}, {0.3714f, 0.5143f}, {0.0571f, 0.0571f}, {0.0571f, 0.0571f},
};
static const sf_poly_t k_sf_polys[] = {
    {0, 6}, {6, 2}, {8, 2}, {10, 13}, {23, 13}, {36, 17},
    {53, 19}, {72, 4}, {76, 2}, {78, 3}, {81, 2}, {83, 19},
    {102, 2}, {104, 2}, {106, 2}, {108, 2}, {110, 13}, {123, 2},
    {125, 2}, {127, 2}, {129, 3}, {132, 5}, {137, 4}, {141, 19},
    {160, 2}, {162, 13}, {175, 19}, {194, 2}, {196, 2}, {198, 13},
    {211, 2}, {213, 28}, {241, 2}, {243, 2}, {245, 14}, {259, 3},
    {262, 5}, {267, 2}, {269, 2}, {271, 2}, {273, 2}, {275, 2},
    {277, 4}, {281, 19}, {300, 3}, {303, 2}, {305, 15}, {320, 24},
    {344, 4}, {348, 17}, {365, 15}, {380, 12}, {392, 3}, {395, 15},
    {410, 15}, {425, 15}, {440, 12}, {452, 2}, {454, 2},
};
static const sf_glyph_t k_sf_glyphs[] = {
    {'A', 0.6286f, 0, 2},
    {'B', 0.6000f, 2, 3},
    {'C', 0.6143f, 5, 1},
    {'D', 0.6000f, 6, 1},
    {'E', 0.5571f, 7, 2},
    {'F', 0.5429f, 9, 2},
    {'G', 0.6286f, 11, 1},
    {'H', 0.6000f, 12, 3},
    {'I', 0.1429f, 15, 1},
    {'J', 0.4857f, 16, 1},
    {'K', 0.6000f, 17, 3},
    {'L', 0.5143f, 20, 1},
    {'M', 0.7429f, 21, 1},
    {'N', 0.6000f, 22, 1},
    {'O', 0.6286f, 23, 1},
    {'P', 0.6000f, 24, 2},
    {'Q', 0.6429f, 26, 2},
    {'R', 0.6000f, 28, 3},
    {'S', 0.6000f, 31, 1},
    {'T', 0.6000f, 32, 2},
    {'U', 0.6000f, 34, 1},
    {'V', 0.6286f, 35, 1},
    {'W', 0.7714f, 36, 1},
    {'X', 0.6000f, 37, 2},
    {'Y', 0.6286f, 39, 3},
    {'Z', 0.6000f, 42, 1},
    {'0', 0.6000f, 43, 1},
    {'1', 0.5143f, 44, 2},
    {'2', 0.6000f, 46, 1},
    {'3', 0.6000f, 47, 1},
    {'4', 0.6000f, 48, 1},
    {'5', 0.6000f, 49, 1},
    {'6', 0.6000f, 50, 2},
    {'7', 0.6000f, 52, 1},
    {'8', 0.6000f, 53, 2},
    {'9', 0.6000f, 55, 2},
    {'-', 0.3714f, 57, 1},
    {'.', 0.1143f, 58, 1},
    {' ', 0.3143f, 59, 0},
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
            if (ns > 0) {
                sf_raster(buf, k_sf_segs, ns, pc, 256);
                ns = 0;
            }
        }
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
            if (ns > 0) {
                sf_raster(buf, k_sf_segs, ns, pc, 256);
                ns = 0;
            }
        }
    }
}

static const float k_oct_c[8] = {1.0f, 0.70710678f, 0.0f, -0.70710678f, -1.0f, -0.70710678f, 0.0f, 0.70710678f};
static const float k_oct_s[8] = {0.0f, 0.70710678f, 1.0f, 0.70710678f, 0.0f, -0.70710678f, -1.0f, -0.70710678f};
static const float k_oct_lit[8] = {0.1464f, 0.0f, 0.1464f, 0.5f, 0.8536f, 1.0f, 0.8536f, 0.5f};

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

static uint16_t mrg_purple_col(float dx, float dy, float d, float m)
{
    float t = clampf(0.5f + (dx * 0.55f + dy * 0.83f) / 342.0f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(152, 88, 174), rgb565(34, 15, 45), t);
    c = mulf(c, 0.93f + 0.12f * m);
    float lt = clampf((-dx * 0.6f - dy * 0.8f) / 242.0f, 0.0f, 1.0f);
    c = add565(c, (int)(22.0f * lt * lt), (int)(15.0f * lt * lt), (int)(24.0f * lt * lt));
    if (d > 166.0f) {
        c = mulf(c, 0.50f + 0.50f * clampf(1.0f - (d - 166.0f) / 5.5f, 0.0f, 1.0f));
    }
    return c;
}

static uint16_t mrg_gun_col(float dx, float dy, float sd, int facet)
{
    float lit = k_oct_lit[facet];
    float t = clampf(0.5f + (dx * 0.55f + dy * 0.83f) / 342.0f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(78, 82, 92), rgb565(18, 20, 25), t);
    c = mulf(c, 0.78f + 0.40f * lit);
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
        /* 晶体边下方的深色斜座 + 一道细抛光倒角线 */
        float t = clampf((d - MRG_CRY) / (MRG_BEV - MRG_CRY), 0.0f, 1.0f);
        uint16_t c = mixf(rgb565(12, 14, 21), rgb565(46, 50, 62), t);
        float k = clampf(0.5f + 0.5f * mrg_cos(fast_atan2(dy, dx) + 2.35619449f), 0.0f, 1.0f);
        if (d < MRG_CRY + 1.5f) {
            c = mixf(c, rgb565(196, 202, 212),
                     clampf(1.0f - (d - MRG_CRY) / 1.5f, 0.0f, 1.0f) * (0.55f + 0.45f * k));
        } else if (t > 0.86f) {
            c = mixf(c, rgb565(96, 102, 114), (t - 0.86f) / 0.14f * (0.35f + 0.45f * k));
        }
        return c;
    }
    float t = clampf(0.5f + (dx * 0.55f + dy * 0.83f) / 342.0f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(100, 104, 113), rgb565(26, 28, 34), t);
    float lit = k_oct_lit[facet];
    c = mulf(c, 0.70f + 0.38f * lit);
    float faa = (float)facet * 0.78539816f;
    float along = -dx * k_oct_s[facet] + dy * k_oct_c[facet];
    float br = fast_sin(along * 2.9f + faa * 3.0f) * 0.55f + fast_sin(along * 6.3f + d * 0.20f) * 0.30f +
               fast_sin(d * 4.1f + faa * 5.0f) * 0.15f;
    c = mulf(c, 1.0f + 0.090f * br);
    float hl = clampf((-dx - dy) / 241.0f, 0.0f, 1.0f);
    c = add565(c, (int)(34.0f * hl * hl * hl), (int)(36.0f * hl * hl * hl), (int)(38.0f * hl * hl * hl));
    if (sd > -2.8f) {
        float e = clampf((sd + 2.8f) / 2.8f, 0.0f, 1.0f);
        if (lit > 0.55f) {
            c = mixf(c, rgb565(212, 217, 222), e * 0.82f);
        } else {
            c = mixf(c, rgb565(12, 14, 19), e * 0.88f);
        }
    }
    if (sd > -0.55f) {
        return rgb565(18, 20, 25);
    }
    return c;
}

static uint16_t mrg_rehaut_col(float dx, float dy, float d)
{
    float t = (d - MRG_DIAL) / (MRG_CRY - MRG_DIAL);
    float lt = clampf(0.5f - (dx * 0.5f + dy * 0.8f) / 150.0f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(8, 10, 16), rgb565(42, 47, 62), lt * (0.30f + 0.70f * t));
    if (d > MRG_CRY - 1.8f) {
        c = mixf(c, rgb565(160, 166, 178), clampf((d - (MRG_CRY - 1.8f)) / 1.4f, 0.0f, 1.0f) * 0.60f);
    }
    if (d < MRG_DIAL + 1.6f) {
        c = mulf(c, 0.35f);
    }
    return c;
}

static uint16_t mrg_dial_col(float dx, float dy, float d, float gsin)
{
    float lt = clampf(0.5f - (dx * 0.55f + dy * 0.80f) / 115.0f * 0.62f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(11, 15, 30), rgb565(50, 60, 92), lt);
    float g = gsin * 0.5f + 0.5f;
    c = mulf(c, 0.93f + 0.10f * g);
    c = add565(c, (int)(4.0f * lt * lt), (int)(6.0f * lt * lt), (int)(10.0f * lt * lt));
    float r = clampf(1.0f - d / 115.0f, 0.0f, 1.0f);
    c = mulf(c, 1.0f + 0.12f * r * r);
    if (d > 108.0f) {
        c = mulf(c, 0.45f + 0.55f * clampf((MRG_DIAL - d) / 7.0f, 0.0f, 1.0f));
    }
    return c;
}

static uint16_t mrg_red_col(float dx, float dy, float d, float r0, float r1)
{
    float t = clampf(0.5f - (dx * 0.6f + dy * 0.8f) / (r1 * 1.05f) * 0.62f, 0.0f, 1.0f);
    float edge = clampf((d - r0) / (r1 - r0), 0.0f, 1.0f);
    float bevel = 0.74f + 0.40f * fast_sin(CF_PI * edge);
    float hl = clampf(1.0f - fabsf((dx * 0.62f + dy * 0.78f) / r1 + 0.42f) * 1.8f, 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(92, 8, 14), rgb565(202, 32, 40), 0.26f + 0.74f * t);
    c = mulf(c, bevel * 0.90f + 0.14f * hl);
    c = add565(c, (int)(44.0f * hl), (int)(18.0f * hl), (int)(14.0f * hl));
    return c;
}

/* 24h 小盘的深红（酒红）环 */
static uint16_t mrg_red_dark_col(float dx, float dy, float d, float r0, float r1)
{
    float R = r1 + 1.0f;
    float lt = clampf(0.5f - (dx * 0.55f + dy * 0.82f) / (R * 1.4f), 0.0f, 1.0f);
    float e = clampf((d - r0) / (r1 - r0), 0.0f, 1.0f);
    uint16_t c = mixf(rgb565(56, 8, 12), rgb565(152, 26, 32), 0.20f + 0.80f * lt);
    return mulf(c, 0.78f + 0.36f * fast_sin(CF_PI * e));
}

static uint16_t mrg_gold_col(float dx, float dy, float d)
{
    (void)d;
    float hl = clampf(0.5f - (dx * 0.6f + dy * 0.8f) / 30.0f, 0.0f, 1.0f);
    return mixf(rgb565(76, 100, 46), rgb565(236, 214, 118), hl);
}

typedef uint16_t (*mrg_disc_fn)(float dx, float dy, float d);
typedef uint16_t (*mrg_ring_fn)(float dx, float dy, float d, float r0, float r1);

/* 小盘单遍着色：外金边 / 环 / 内金线 / 内盘（外沿抗锯齿） */
static void mrg_sub_paint(uint16_t *buf, float cx, float cy, float R, float rr0, float rr1, float gw,
                          mrg_disc_fn disc_fn, mrg_ring_fn ring_fn)
{
    float ri = rr0 - gw;
    int x0 = (int)floorf(cx - R - 1.5f), x1 = (int)ceilf(cx + R + 1.5f);
    int y0 = (int)floorf(cy - R - 1.5f), y1 = (int)ceilf(cy + R + 1.5f);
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
        float dy = (float)y + 0.5f - cy;
        uint16_t *row = &buf[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            float dx = (float)x + 0.5f - cx;
            float d = fast_sqrt(dx * dx + dy * dy);
            if (d > R + 0.6f) {
                continue;
            }
            float cov = clampf(R - d + 0.5f, 0.0f, 1.0f);
            uint16_t c;
            if (d > rr1 + 0.5f) {
                c = mrg_gold_col(dx, dy, d);
            } else if (d > rr1 - 0.5f) {
                c = mixf(mrg_gold_col(dx, dy, d), ring_fn(dx, dy, d, rr0, rr1), rr1 + 0.5f - d);
            } else if (d > rr0 + 0.5f) {
                c = ring_fn(dx, dy, d, rr0, rr1);
            } else if (d > rr0 - 0.5f) {
                c = mixf(ring_fn(dx, dy, d, rr0, rr1), mrg_gold_col(dx, dy, d), rr0 + 0.5f - d);
            } else if (d > ri + 0.5f) {
                c = mrg_gold_col(dx, dy, d);
            } else if (d > ri - 0.5f) {
                c = mixf(mrg_gold_col(dx, dy, d), disc_fn(dx, dy, d), ri + 0.5f - d);
            } else {
                c = disc_fn(dx, dy, d);
            }
            bl_px(&row[x], c, cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f));
        }
    }
}

/* 小盘棒状时标（带投影与斜边） */
static void mrg_baton(uint16_t *buf, float cx, float cy, float ang, float r0, float r1, float hw, uint16_t col)
{
    float a = ang * (CF_PI / 180.0f);
    float ux = fast_sin(a), uy = -mrg_cos(a);
    float p0x = cx + ux * r0, p0y = cy + uy * r0;
    float p1x = cx + ux * r1, p1y = cy + uy * r1;
    capsule(buf, p0x + 0.7f, p0y + 0.9f, p1x + 0.7f, p1y + 0.9f, hw + 0.9f, hw + 0.9f, rgb565(4, 5, 9), 141);
    capsule(buf, p0x, p0y, p1x, p1y, hw + 0.55f, hw + 0.55f, rgb565(112, 116, 128), 242);
    capsule(buf, p0x, p0y, p1x, p1y, hw, hw, col, 256);
}

/* 带方向光照渐变的小圆盘（螺丝 / 轴心用） */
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
            uint16_t c = mixf(rgb565(8, 13, 27), rgb565(58, 82, 112), lit);
            bool line = false;
            if (u * u + v * v < 1.02f) {
                for (int i = 0; i < 5; i++) {
                    if (fabsf(v - lats[i]) * R < 0.42f) {
                        line = true;
                        break;
                    }
                }
                if (!line) {
                    float sv = fast_sqrt(1.0f - v * v > 0.0f ? 1.0f - v * v : 0.0f);
                    float thr = 0.42f / R * (sv > 0.55f ? sv : 0.55f) * 1.25f;
                    for (int i = 0; i < 5; i++) {
                        if (fabsf(u - lons[i] * sv) < thr) {
                            line = true;
                            break;
                        }
                    }
                }
            }
            if (line) {
                c = mixf(c, rgb565(166, 180, 198), 0.74f);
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
    return fminf(fmaxf(qx, qy), 0.0f) +
           fast_sqrt((qx > 0.0f ? qx * qx : 0.0f) + (qy > 0.0f ? qy * qy : 0.0f)) - cr;
}

/* 悬浮感立体时标：右下投影 + 金属红斜切边框 + 凸起夜光芯（边缘平滑抗锯齿） */
static void mrg_marker(uint16_t *buf, float ang, float r0, float r1, float off, float hw0, float hw1)
{
    float a = ang * (CF_PI / 180.0f);
    float rax = fast_sin(a), ray = -mrg_cos(a);
    float tax = mrg_cos(a), tay = fast_sin(a);
    int nside = off > 0.0f ? 2 : 1;
    float taxtay = 2.0f * tax + 2.6f * tay, raxray = 2.0f * rax + 2.6f * ray;
    for (int si = 0; si < nside; si++) {
        float sgn = off > 0.0f ? (si == 0 ? -1.0f : 1.0f) : 0.0f;
        pt_t p0 = polar(ang, r0 - 4.0f), p1 = polar(ang, r1 + 4.0f);
        float mg = 15.0f + off;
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
                float su = u - taxtay, sv = v - raxray;
                if (sv >= r0 - 2.5f && sv <= r1 + 4.0f && fabsf(su) < 14.0f) {
                    float tv_s = clampf((sv - r0) / (r1 - r0), 0.0f, 1.0f);
                    float hw_s = hw0 + (hw1 - hw0) * tv_s;
                    float sds = mrg_rr_sd(su, sv, r0, r1, hw_s, 2.8f) - 1.2f;
                    if (sds < 0.5f) {
                        float sc = 0.5f - sds;
                        if (sc > 1.0f) {
                            sc = 1.0f;
                        }
                        bl_px(&row[x], rgb565(3, 4, 7), (int)(sc * 0.52f * 256.0f + 0.5f));
                    }
                }
                if (v < r0 - 1.5f || v > r1 + 1.5f || fabsf(u) > hw1 + 2.0f) {
                    continue;
                }
                float tv = clampf((v - r0) / (r1 - r0), 0.0f, 1.0f);
                float hw = hw0 + (hw1 - hw0) * tv;
                float sd = mrg_rr_sd(u, v, r0, r1, hw, 2.8f);
                if (sd > 0.5f) {
                    continue;
                }
                float cov = clampf(0.5f - sd, 0.0f, 1.0f);
                float fw = 3.50f;
                float lhw = hw - fw;
                float lr0 = r0 + fw + 0.2f, lr1 = r1 - fw - 0.2f;
                float lsd = mrg_rr_sd(u, v, lr0, lr1, lhw, 1.4f);
                float depth = -sd;
                /* 红金属框 */
                float lt = clampf(0.5f - u * 0.075f - (tv - 0.5f) * 0.55f, 0.0f, 1.0f);
                uint16_t fc = mixf(rgb565(104, 10, 17), rgb565(212, 40, 44), 0.22f + 0.82f * lt);
                if (lsd >= 0.0f && lsd < 1.4f) {
                    fc = mixf(fc, rgb565(28, 3, 6), clampf(1.0f - lsd / 1.4f, 0.0f, 1.0f) * 0.88f);
                }
                if (depth < 2.2f) {
                    float b = 1.0f - depth / 2.2f;
                    float lit = clampf(0.5f - u * 0.09f - (tv - 0.5f) * 0.66f, 0.0f, 1.0f);
                    if (lit > 0.52f) {
                        fc = mixf(fc, rgb565(252, 138, 112), (lit - 0.28f) * b * 0.85f);
                    } else {
                        fc = mixf(fc, rgb565(48, 4, 8), (0.52f - lit) * b * 0.95f);
                    }
                } else if (lsd < 2.0f) {
                    float lip = clampf(1.0f - (lsd - 0.5f) / 1.5f, 0.0f, 1.0f);
                    float lit = clampf(0.5f - u * 0.11f - (tv - 0.5f) * 0.85f, 0.0f, 1.0f);
                    if (lsd < 0.5f) {
                        fc = rgb565(16, 3, 5);
                    } else if (lit > 0.5f) {
                        fc = mixf(fc, rgb565(250, 122, 98), lip * 0.55f);
                    } else {
                        fc = mixf(fc, rgb565(44, 3, 7), lip * 0.75f);
                    }
                }
                /* 夜光嵌片 */
                float cov_l = clampf(0.5f - lsd, 0.0f, 1.0f);
                uint16_t c = fc;
                if (cov_l > 0.0f) {
                    float wall = clampf((lsd + 2.4f) / 2.4f, 0.0f, 1.0f);
                    float top = clampf(0.5f - u * 0.10f - (tv - 0.5f) * 0.85f, 0.0f, 1.0f);
                    uint16_t lc = mixf(rgb565(226, 231, 225), rgb565(252, 253, 248), top);
                    if (wall > 0.0f) {
                        uint16_t sidec = mixf(rgb565(92, 104, 98), rgb565(168, 178, 170), top);
                        lc = mixf(lc, sidec, wall * wall * 0.75f);
                    }
                    float sw = lhw * 0.80f;
                    if (sw < 1.0f) {
                        sw = 1.0f;
                    }
                    float spec = clampf(1.0f - fabsf(u + lhw * 0.36f) / sw, 0.0f, 1.0f) *
                                 clampf(1.0f - fabsf(tv - 0.32f) / 0.30f, 0.0f, 1.0f);
                    lc = add565(lc, (int)(6.0f * spec), (int)(6.0f * spec), (int)(6.0f * spec));
                    c = mixf(fc, lc, cov_l);
                }
                bl_px(&row[x], c, cov >= 1.0f ? 256 : (int)(cov * 256.0f + 0.5f));
            }
        }
    }
}

static void mrg_screw(uint16_t *bg, float sx, float sy, float ang)
{
    mrg_sdisc(bg, sx, sy, 14.2f, rgb565(118, 123, 132), rgb565(22, 24, 30), 30.0f);
    mrg_sdisc(bg, sx, sy, 12.4f, rgb565(40, 43, 50), rgb565(140, 146, 156), 26.1f);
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
            uint16_t c = mixf(rgb565(46, 50, 58), rgb565(128, 134, 146), lt);
            c = mulf(c, 0.92f + 0.08f * fast_sin(d * 3.4f + 0.6f));
            if (d < 2.2f) {
                c = mulf(c, 0.62f);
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
                hw + 0.50f, rgb565(170, 174, 182), 128);
    }
    for (int i = 0; i < 2; i++) {
        float ax = arms[i][0], ay = arms[i][1], L = arms[i][2], hw = arms[i][3];
        capsule(bg, sx - ax * L, sy - ay * L, sx + ax * L, sy + ay * L, hw, hw, rgb565(16, 18, 22), 256);
    }
    fill_disc(bg, sx, sy, 2.6f, rgb565(12, 14, 18), 256);
}

/* 逐 x 预计算的正弦/余弦表：把盘面细纹与紫壳斑驳的逐像素 2 次 sin 降为 2 次乘加 */
static float s_dlg_s[CF_W], s_dlg_c[CF_W]; /* sin/cos(dx * 1.95) */
static float s_p1s[CF_W], s_p1c[CF_W];     /* sin/cos(dx * 0.085) */
static float s_p2s[CF_W], s_p2c[CF_W];     /* sin/cos(dx * 0.145) */
static bool s_mrg_tabs;

static void mrg_init_tabs(void)
{
    if (s_mrg_tabs) {
        return;
    }
    for (int x = 0; x < CF_W; x++) {
        float dx = (float)x + 0.5f - CF_CX;
        float a = dx * 1.95f;
        s_dlg_s[x] = fast_sin(a);
        s_dlg_c[x] = mrg_cos(a);
        a = dx * 0.085f;
        s_p1s[x] = fast_sin(a);
        s_p1c[x] = mrg_cos(a);
        a = dx * 0.145f;
        s_p2s[x] = fast_sin(a);
        s_p2c[x] = mrg_cos(a);
    }
    s_mrg_tabs = true;
}

static inline float mrg_rrect_sd(float dx, float dy, float hx, float hy, float cr)
{
    float qx = fabsf(dx) - (hx - cr);
    float qy = fabsf(dy) - (hy - cr);
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float m = qx > qy ? qx : qy;
    return fast_sqrt(ox * ox + oy * oy) + (m < 0.0f ? m : 0.0f) - cr;
}

/* ---- 三个小盘的内盘着色（与预览脚本同公式） ---- */
static uint16_t mrg_d24_col(float dx, float dy, float d)
{
    const float ri = MRG_R24 - 7.5f; /* 22.5 */
    uint16_t c = mixf(rgb565(10, 13, 24), rgb565(40, 48, 72),
                      clampf(0.5f - (dx * 0.55f + dy * 0.8f) / (2.0f * ri) * 0.78f, 0.0f, 1.0f));
    return mulf(c, 0.95f + 0.07f * (fast_sin(d * 2.4f) * 0.5f + 0.5f));
}

static uint16_t mrg_dwt_col(float dx, float dy, float d)
{
    const float ri = MRG_RWT - 10.9f; /* 23.6 */
    uint16_t c = mixf(rgb565(8, 12, 22), rgb565(50, 58, 80),
                      clampf(0.5f - (dx * 0.55f + dy * 0.8f) / (2.0f * ri) * 0.80f, 0.0f, 1.0f));
    c = mulf(c, 1.0f + 0.02f * fast_sin(d * 1.8f));
    if (d > ri - 1.8f) {
        c = mulf(c, 0.62f + 0.38f * clampf((ri - d) / 1.8f, 0.0f, 1.0f));
    }
    return c;
}

static uint16_t mrg_d6_col(float dx, float dy, float d)
{
    const float ri = MRG_R6 - 8.3f; /* 26.2 */
    uint16_t c = mixf(rgb565(30, 12, 18), rgb565(106, 50, 58),
                      clampf(0.5f - (dx * 0.55f + dy * 0.82f) / (2.0f * ri) * 0.84f, 0.0f, 1.0f));
    c = mulf(c, 0.93f + 0.11f * (fast_sin(dx * 1.8f + 0.8f * fast_sin(dy * 0.18f)) * 0.5f + 0.5f));
    c = mulf(c, 1.0f + 0.06f * fast_sin(d * 2.2f));
    if (d > ri - 2.0f) {
        c = mulf(c, 0.55f + 0.45f * clampf((ri - d) / 2.0f, 0.0f, 1.0f));
    }
    return c;
}

static void bake_mrg(uint16_t *bg, int year, int mon, int mday, bool valid)
{
    /* ---- 1) 基础扫描：紫壳 / 枪灰托架 / 八边形表圈 / 晶体边 / rehaut / 盘面 ---- */
    mrg_init_tabs();
    const float case1 = MRG_CASE + 1.5f;
    const float c2lim = (MRG_CASE + 0.5f) * (MRG_CASE + 0.5f);
    int ybase0 = (int)(CF_CY - case1), ybase1 = (int)(CF_CY + case1);
    if (ybase0 < 0) {
        ybase0 = 0;
    }
    if (ybase1 > CF_H - 1) {
        ybase1 = CF_H - 1;
    }
    for (int y = ybase0; y <= ybase1; y++) {
        float dy = (float)y + 0.5f - CF_CY;
        float lim2 = c2lim - dy * dy;
        if (lim2 <= 0.0f) {
            continue;
        }
        float lim = fast_sqrt(lim2);
        int xa = (int)(CF_CX - lim) - 1, xb = (int)(CF_CX + lim) + 1;
        if (xa < 0) {
            xa = 0;
        }
        if (xb > CF_W - 1) {
            xb = CF_W - 1;
        }
        uint16_t *row = &bg[(size_t)y * CF_W];
        float dc = 0.6f * fast_sin(dy * 0.10f);
        float dcs = fast_sin(dc), dcc = mrg_cos(dc);
        float a1 = dy * 0.125f + 0.7f;
        float a1s = fast_sin(a1), a1c = mrg_cos(a1);
        float a2 = 2.1f - dy * 0.11f;
        float a2s = fast_sin(a2), a2c = mrg_cos(a2);
        for (int x = xa; x <= xb; x++) {
            float dx = (float)x + 0.5f - CF_CX;
            float r2 = dx * dx + dy * dy;
            if (r2 > c2lim) {
                continue;
            }
            float d = fast_sqrt(r2);
            if (d < MRG_CRY - 1.0f) {
                if (d >= MRG_DIAL) {
                    row[x] = mrg_rehaut_col(dx, dy, d);
                } else {
                    row[x] = mrg_dial_col(dx, dy, d, s_dlg_s[x] * dcc + s_dlg_c[x] * dcs);
                }
                continue;
            }
            float ccase = clampf(MRG_CASE - d + 0.5f, 0.0f, 1.0f);
            /* 八边形两条 SDF 共用一次 8 轴求值（用最大投影 + 最近面） */
            float om = -1e9f;
            int fa = 0;
            for (int k = 0; k < 8; k++) {
                float t = dx * k_oct_c[k] + dy * k_oct_s[k];
                if (t > om) {
                    om = t;
                    fa = k;
                }
            }
            float sg = om - MRG_GUN, so = om - MRG_A;
            if (sg > -0.5f || d < MRG_CRY + 1.0f || ccase < 1.0f) {
                float m = 0.62f * (s_p1s[x] * a1c + s_p1c[x] * a1s) +
                          0.38f * (s_p2s[x] * a2c + s_p2c[x] * a2s);
                bl_px(&row[x], mrg_purple_col(dx, dy, d, m), (int)(ccase * 256.0f + 0.5f));
            }
            if (d > MRG_CRY - 1.5f) {
                if (sg < 1.0f) {
                    bl_px(&row[x], mrg_gun_col(dx, dy, sg, fa),
                          (int)(clampf(0.5f - sg, 0.0f, 1.0f) * ccase * 256.0f + 0.5f));
                }
                if (so < 1.0f) {
                    bl_px(&row[x], mrg_bezel_col(dx, dy, d, so, fa),
                          (int)(clampf(0.5f - so, 0.0f, 1.0f) * ccase * 256.0f + 0.5f));
                }
            }
            if (d < MRG_CRY + 1.0f) {
                float cov = clampf(MRG_CRY - d + 0.5f, 0.0f, 1.0f);
                uint16_t dcol = (d >= MRG_DIAL)
                                    ? mrg_rehaut_col(dx, dy, d)
                                    : mrg_dial_col(dx, dy, d, s_dlg_s[x] * dcc + s_dlg_c[x] * dcs);
                bl_px(&row[x], dcol, (int)(cov * 256.0f + 0.5f));
            }
        }
    }

    /* ---- 2) rehaut 分钟轨道 + 功能小标 ---- */
    for (int k = 1; k < 60; k++) {
        if (k % 5 == 0) {
            mrg_tick(bg, CF_CX, CF_CY, (float)k * 6.0f, 120.2f, 124.8f, 0.95f, rgb565(206, 210, 220), 240);
        } else {
            mrg_tick(bg, CF_CX, CF_CY, (float)k * 6.0f, 122.4f, 124.8f, 0.50f, rgb565(150, 156, 170), 179);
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
            sf_arc(bg, labs[i].s, labs[i].a, labs[i].r, labs[i].cap + 0.2f, 0.58f, rgb565(198, 202, 212), 1.3f,
                   false, CF_CX, CF_CY, 0, 0, 0);
        }
    }

    /* ---- 3) 12 点 24h 小盘（深红环 + 12 条棒状刻度） ---- */
    {
        const float x = MRG_P24X, y = MRG_P24Y, R = MRG_R24;
        const float rr1 = R - 1.0f, rr0 = rr1 - 5.6f;
        mrg_sub_paint(bg, x, y, R, rr0, rr1, 0.9f, mrg_d24_col, mrg_red_dark_col);
        for (int k = 0; k < 12; k++) {
            if (k % 6 == 0) {
                continue;
            }
            mrg_baton(bg, x, y, (float)k * 30.0f, 15.0f, 21.2f, 1.05f, rgb565(238, 242, 246));
        }
        sf_text(bg, x, y - 13.6f, "24", 6.0f, 0.96f, rgb565(240, 243, 247), 0.9f, 1, rgb565(6, 8, 12), 0);
        sf_text(bg, x, y + 13.8f, "12", 6.2f, 0.98f, rgb565(240, 243, 247), 0.9f, 1, rgb565(6, 8, 12), 0);
    }

    /* ---- 4) 8 点世界时间小盘（红环白字 SMTWTFS/LMH + 经纬网地球） ---- */
    {
        const float x = MRG_PWTX, y = MRG_PWTY, R = MRG_RWT;
        const float rr1 = R - 1.0f, rr0 = rr1 - 9.0f;
        mrg_sub_paint(bg, x, y, R, rr0, rr1, 0.9f, mrg_dwt_col, mrg_red_col);
        mrg_globe(bg, x, y + 0.4f, 17.4f);
        const float rtxt = (rr0 + rr1) * 0.5f;
        sf_arc(bg, "SMTWTFS", 0.0f, rtxt, 4.7f, 0.82f, rgb565(250, 250, 247), 3.0f, false, x, y, 1, rgb565(66, 4, 8), 0);
        sf_arc(bg, "LMH", 180.0f, rtxt, 4.7f, 0.82f, rgb565(250, 250, 247), 4.8f, true, x, y, 1, rgb565(66, 4, 8), 0);
        static const struct {
            const char *s;
            float ang, cap;
        } wtl[] = {{"N", 0.0f, 3.0f},   {"LAT.", 62.0f, 2.5f}, {"DST", 100.0f, 2.5f},
                   {"STD", 140.0f, 2.5f}, {"AT", 172.0f, 2.5f},  {"PM", 205.0f, 2.5f}};
        for (unsigned i = 0; i < sizeof(wtl) / sizeof(wtl[0]); i++) {
            float ra = wtl[i].ang * (CF_PI / 180.0f);
            float px = x + fast_sin(ra) * 20.7f, py = y - mrg_cos(ra) * 20.7f;
            sf_text(bg, px, py, wtl[i].s, wtl[i].cap, 0.40f, rgb565(232, 236, 243), 0.45f, 1, rgb565(6, 8, 14), 0);
        }
    }

    /* ---- 5) 6 点世界时间 12h 小盘（红环 + 12 条棒状刻度） ---- */
    {
        const float x = MRG_P6X, y = MRG_P6Y, R = MRG_R6;
        const float rr1 = R - 1.0f, rr0 = rr1 - 6.4f;
        mrg_sub_paint(bg, x, y, R, rr0, rr1, 0.9f, mrg_d6_col, mrg_red_col);
        for (int k = 0; k < 12; k++) {
            if (k % 6 == 0) {
                continue;
            }
            mrg_baton(bg, x, y, (float)k * 30.0f, 18.4f, 24.8f, 1.35f, rgb565(238, 242, 246));
        }
        sf_text(bg, x, y - 19.8f, "12", 6.6f, 1.02f, rgb565(242, 244, 248), 1.0f, 1, rgb565(6, 8, 12), 0);
        sf_text(bg, x, y + 20.2f, "6", 6.8f, 1.04f, rgb565(242, 244, 248), 1.5f, 1, rgb565(6, 8, 12), 0);
    }
    /* P / A（世界时间 AM/PM）在 8 点与 6 点小盘之间 */
    sf_text(bg, 144.0f, 210.0f, "P", 5.2f, 0.82f, rgb565(214, 218, 225), 1.5f, 1, rgb565(8, 10, 15), 0);
    sf_text(bg, 154.0f, 213.0f, "A", 5.2f, 0.82f, rgb565(214, 218, 225), 1.5f, 1, rgb565(8, 10, 15), 0);

    /* ---- 6) 红框夜光时标（3 点 / 8 点恢复为完整刻度） ---- */
    mrg_marker(bg, 0.0f, 78.0f, 107.0f, 10.5f, 5.7f, 6.4f);
    {
        static const float marks[][5] = {
            {30.0f, 88.0f, 111.0f, 7.6f, 8.4f},  {60.0f, 87.0f, 111.0f, 7.6f, 8.4f},
            {90.0f, 107.0f, 116.0f, 4.2f, 4.6f}, {120.0f, 90.0f, 112.0f, 6.4f, 7.2f},
            {150.0f, 92.0f, 113.0f, 7.6f, 8.4f}, {180.0f, 94.0f, 113.0f, 7.8f, 8.6f},
            {210.0f, 92.0f, 113.0f, 7.6f, 8.4f}, {240.0f, 96.0f, 114.0f, 7.2f, 8.0f},
            {270.0f, 102.0f, 114.0f, 7.2f, 8.0f}, {300.0f, 86.0f, 109.0f, 7.6f, 8.4f},
            {330.0f, 85.0f, 109.0f, 7.6f, 8.4f}};
        for (unsigned i = 0; i < sizeof(marks) / sizeof(marks[0]); i++) {
            mrg_marker(bg, marks[i][0], marks[i][1], marks[i][2], 0.0f, marks[i][3], marks[i][4]);
        }
    }

    /* ---- 7a) 3 点位红框 LCD：星期 / NYC / CHI ---- */
    {
        const float lx = MRG_LCDX, ly = MRG_LCDY;
        const float HX = 15.5f, HY = 18.5f;
        int xa = (int)(lx - 20.0f), xb = (int)(lx + 20.0f);
        int ya = (int)(ly - 23.0f), yb = (int)(ly + 23.0f);
        for (int y = ya; y <= yb; y++) {
            if (y < 0 || y >= CF_H) {
                continue;
            }
            uint16_t *row = &bg[(size_t)y * CF_W];
            float dy = (float)y + 0.5f - ly;
            float by = 0.5f - dy * 0.86f / 30.0f;
            for (int x = xa; x <= xb; x++) {
                if (x < 0 || x >= CF_W) {
                    continue;
                }
                float dx = (float)x + 0.5f - lx;
                float so = mrg_rrect_sd(dx, dy, HX, HY, 4.4f);
                if (so > 0.5f) {
                    continue;
                }
                float t30 = clampf(by - dx * 0.5f / 30.0f, 0.0f, 1.0f);
                uint16_t c;
                if (so > -1.2f) {
                    c = mixf(rgb565(44, 9, 13), rgb565(14, 3, 6), t30);
                } else {
                    float sr = mrg_rrect_sd(dx, dy, HX - 1.2f, HY - 1.2f, 3.6f);
                    if (sr > -0.45f) {
                        c = mixf(rgb565(26, 5, 8), rgb565(120, 16, 22), t30);
                    } else if (sr > -2.6f) {
                        c = mixf(rgb565(110, 12, 20), rgb565(224, 56, 54), t30);
                        if (sr > -3.15f) {
                            c = mixf(c, rgb565(250, 148, 126), 0.40f * t30);
                        } else if (sr < -3.6f) {
                            c = mulf(c, 0.72f);
                        }
                    } else {
                        float sl = mrg_rrect_sd(dx, dy, HX - 3.9f, HY - 3.9f, 2.6f);
                        if (sl > -0.62f) {
                            float t26 = clampf(0.5f - (dx * 0.5f + dy * 0.86f) / 26.0f, 0.0f, 1.0f);
                            c = mixf(rgb565(150, 146, 140), rgb565(206, 202, 194), t26);
                        } else {
                            float sw = mrg_rrect_sd(dx, dy, HX - 4.6f, HY - 4.6f, 2.2f);
                            if (sw < 0.35f) {
                                c = mixf(rgb565(7, 10, 9), rgb565(19, 26, 23), clampf((dy + 16.0f) / 32.0f, 0.0f, 1.0f));
                            } else {
                                c = rgb565(10, 13, 12);
                            }
                        }
                    }
                }
                bl_px(&row[x], c, (int)(clampf(0.5f - so, 0.0f, 1.0f) * 256.0f + 0.5f));
            }
        }
        capsule(bg, lx - 8.2f, ly - 7.0f, lx + 8.2f, ly - 7.0f, 0.38f, 0.38f, rgb565(128, 142, 132), 205);
        capsule(bg, lx - 8.2f, ly + 3.4f, lx + 8.2f, ly + 3.4f, 0.38f, 0.38f, rgb565(128, 142, 132), 205);
        static const char *const k_wd[7] = {"MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"};
        const char *wd = "---";
        if (valid && mday >= 1 && mday <= 31) {
            static const int t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
            int yy = year > 0 ? year : 2000;
            int mm = (mon >= 1 && mon <= 12) ? mon : 1;
            int w = (yy + yy / 4 - yy / 100 + yy / 400 + t[mm - 1] + mday) % 7; /* 0=Sun */
            wd = k_wd[(w + 6) % 7];
        }
        sf_text(bg, lx, ly - 11.0f, wd, 3.8f, 0.44f, rgb565(150, 176, 160), 0.9f, 0, 0, 0);
        sf_text(bg, lx, ly - 2.2f, "NYC", 7.6f, 0.92f, rgb565(236, 246, 240), 0.9f, 1, rgb565(2, 4, 3), 0);
        sf_text(bg, lx, ly + 8.6f, "CHI", 7.6f, 0.92f, rgb565(236, 246, 240), 0.9f, 1, rgb565(2, 4, 3), 0);
    }

    /* ---- 7b) 4 点位菱形日期窗（斜边金属框 + 黑玻璃高光 + 平滑大字） ---- */
    {
        const float dx0 = MRG_DATE_X, dy0 = MRG_DATE_Y;
        int xa = (int)(dx0 - 18.0f), xb = (int)(dx0 + 18.0f);
        int ya = (int)(dy0 - 18.0f), yb = (int)(dy0 + 18.0f);
        for (int y = ya; y <= yb; y++) {
            if (y < 0 || y >= CF_H) {
                continue;
            }
            uint16_t *row = &bg[(size_t)y * CF_W];
            float dy = (float)y + 0.5f - dy0;
            for (int x = xa; x <= xb; x++) {
                if (x < 0 || x >= CF_W) {
                    continue;
                }
                float dx = (float)x + 0.5f - dx0;
                float a = fabsf(dx) + fabsf(dy);
                if (a > 16.0f) {
                    continue;
                }
                float cov = clampf(0.5f - (a - 15.6f) * 0.70710678f, 0.0f, 1.0f);
                if (cov <= 0.0f) {
                    continue;
                }
                uint16_t c;
                if (a > 12.8f) {
                    float e = (a - 12.8f) / 2.8f;
                    float lt = clampf(0.5f - (dx * 0.55f + dy * 0.83f) / 22.0f, 0.0f, 1.0f);
                    c = mixf(rgb565(46, 50, 58), rgb565(206, 210, 216), lt);
                    c = mulf(c, 0.80f + 0.32f * fast_sin(CF_PI * e));
                    if (e > 0.86f) {
                        c = rgb565(30, 32, 38);
                    } else if (e < 0.18f) {
                        c = mulf(c, 0.50f);
                    }
                } else {
                    float lt = clampf(0.5f - (dx + dy) / 26.0f, 0.0f, 1.0f);
                    c = mixf(rgb565(6, 7, 10), rgb565(30, 34, 41), lt * 0.75f + 0.25f * (1.0f - a / 12.8f));
                    float gl = clampf(1.0f - fabsf((dx + dy) * 0.7f + 5.5f) / 3.4f, 0.0f, 1.0f);
                    c = add565(c, (int)(42.0f * gl * gl), (int)(46.0f * gl * gl), (int)(52.0f * gl * gl));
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
            sf_text(bg, dx0, dy0, dt, 12.2f, 1.50f, rgb565(242, 244, 247), 1.5f, 1, rgb565(8, 10, 14), 0);
        } else {
            sf_text(bg, dx0, dy0, dt, 8.6f, 1.06f, rgb565(242, 244, 247), 0.5f, 1, rgb565(8, 10, 14), 0);
        }
    }

    /* ---- 8) 中央红字 MR-G / CASIO ---- */
    sf_text(bg, 231.0f, 172.0f, "MR-G", 11.4f, 1.62f, rgb565(212, 34, 42), 1.8f, 3, rgb565(52, 6, 10),
            rgb565(250, 104, 88));
    sf_text(bg, 231.0f, 187.5f, "CASIO", 6.4f, 0.90f, rgb565(236, 239, 242), 1.5f, 1, rgb565(8, 8, 14), 0);

    /* ---- 9) 表圈：4 颗十字螺丝 + G-SHOCK / MR-G 刻字 ---- */
    {
        static const float sa[4] = {32.0f, 148.0f, 212.0f, 328.0f};
        for (int k = 0; k < 4; k++) {
            pt_t sc = polar(sa[k], 145.5f);
            mrg_screw(bg, sc.x, sc.y, sa[k]);
        }
    }
    sf_arc(bg, "G-SHOCK", 0.0f, 144.0f, 12.6f, 1.48f, rgb565(176, 180, 186), 4.0f, false, CF_CX, CF_CY, 3,
           rgb565(18, 20, 24), rgb565(218, 222, 226));
    sf_arc(bg, "MR-G", 180.0f, 145.0f, 12.6f, 1.48f, rgb565(176, 180, 186), 7.2f, true, CF_CX, CF_CY, 3,
           rgb565(18, 20, 24), rgb565(218, 222, 226));

    /* ---- 10) 晶体反光（很轻的斜向光带，只扫圆内包围盒） ---- */
    {
        int ya = (int)(CF_CY - MRG_CRY), yb = (int)(CF_CY + MRG_CRY);
        for (int y = ya; y <= yb; y++) {
            float dy = (float)y + 0.5f - CF_CY;
            float l2 = (MRG_CRY - 0.5f) * (MRG_CRY - 0.5f) - dy * dy;
            if (l2 <= 0.0f) {
                continue;
            }
            float lim = fast_sqrt(l2);
            int xa = (int)(CF_CX - lim), xb = (int)(CF_CX + lim) + 1;
            if (xa < 0) {
                xa = 0;
            }
            if (xb > CF_W - 1) {
                xb = CF_W - 1;
            }
            uint16_t *row = &bg[(size_t)y * CF_W];
            float sx_base = dy * 0.73f;
            for (int x = xa; x <= xb; x++) {
                float dx = (float)x + 0.5f - CF_CX;
                float s = dx * 0.68f + sx_base;
                float b1 = 1.0f - fabsf(s + 42.0f) / 40.0f;
                if (b1 < 0.0f) {
                    b1 = 0.0f;
                }
                float b2 = 1.0f - fabsf(s - 54.0f) / 15.0f;
                if (b2 < 0.0f) {
                    b2 = 0.0f;
                }
                if (b1 <= 0.0f && b2 <= 0.0f) {
                    continue;
                }
                float d2 = dx * dx + dy * dy;
                if (d2 > (MRG_CRY - 0.5f) * (MRG_CRY - 0.5f)) {
                    continue;
                }
                float d = fast_sqrt(d2);
                float al = (0.055f * b1 * b1 + 0.028f * b2 * b2) * clampf(MRG_CRY - d, 0.0f, 1.0f);
                if (al > 0.004f) {
                    bl_px(&row[x], rgb565(186, 202, 224), (int)(al * 256.0f + 0.5f));
                }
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
        capsule(ts_fb, x0 + 0.8f, y0 + 1.1f, x1 + 0.8f, y1 + 1.1f, w0, w1, rgb565(4, 6, 10), 128);
    }
    capsule(ts_fb, x0, y0, x1, y1, w0, w1, col, 256);
    dirty_seg(x0, y0, x1, y1, w0 + 3.0f);
}

/* MR-G 剑针：分面银色金属框（左上亮/右下暗）+ 白色夜光芯（深色缝 + 亮面）+ 右下投影 */
static inline float mrg_sword_hw(float u, float back, float tip, float hw_base, float hw_mid, float sh)
{
    if (u < -back || u > tip) {
        return -1.0f;
    }
    if (u < 0.0f) {
        return 1.0f + (hw_base - 1.0f) * clampf((u + back) / back, 0.0f, 1.0f);
    }
    if (u <= sh) {
        return hw_base + (hw_mid - hw_base) * clampf(u / sh, 0.0f, 1.0f);
    }
    float q = (tip - u) / (tip - sh);
    if (q <= 0.0f) {
        return 0.0f;
    }
    float q3 = q * q * q;
    return hw_mid * fast_sqrt(fast_sqrt(q3));
}

static void mrg_sword(float ang, float back, float tip, float hw_base, float hw_mid, float lume_end, float lw0,
                      float lw1, float lume_start)
{
    float a = ang * (CF_PI / 180.0f);
    float ux = fast_sin(a), uy = -mrg_cos(a);
    float vx = mrg_cos(a), vy = fast_sin(a);
    float lit_dot = vx * (-0.6f) + vy * (-0.8f);
    pt_t p0 = {CF_CX + ux * (-back), CF_CY + uy * (-back)};
    pt_t p1 = {CF_CX + ux * tip, CF_CY + uy * tip};
    float mm = (hw_base > hw_mid ? hw_base : hw_mid) + 3.0f;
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
    float sh = tip * 0.60f;
    /* 右下投影（屏幕 +2.4, +3.0） */
    for (int y = y0; y <= y1; y++) {
        float py = (float)y + 0.5f - 3.0f - CF_CY;
        uint16_t *row = &ts_fb[(size_t)y * CF_W];
        for (int x = x0; x <= x1; x++) {
            float px = (float)x + 0.5f - 2.4f - CF_CX;
            float u = px * ux + py * uy;
            if (u < -back - 1.0f || u > tip + 1.0f) {
                continue;
            }
            float w = mrg_sword_hw(u, back, tip, hw_base, hw_mid, sh);
            if (w <= 0.0f) {
                continue;
            }
            float v = px * vx + py * vy;
            float s = w - fabsf(v) + 0.6f;
            if (s > 0.0f) {
                if (s > 1.0f) {
                    s = 1.0f;
                }
                bl_px(&row[x], rgb565(3, 4, 8), (int)(s * 0.55f * 256.0f + 0.5f));
            }
        }
    }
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
            float w = mrg_sword_hw(u, back, tip, hw_base, hw_mid, sh);
            float av = fabsf(v);
            if (w <= 0.0f || av > w + 0.9f) {
                continue;
            }
            float cov = clampf(w - av + 0.5f, 0.0f, 1.0f);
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
            if (wl > 0.4f && av <= wl + 0.85f) {
                if (av > wl - 0.40f) {
                    c = rgb565(58, 64, 76);      /* 夜光缝 */
                } else if (av > wl - 0.95f) {
                    c = rgb565(206, 212, 208);   /* 夜光边 */
                } else {
                    c = mixf(rgb565(238, 241, 236), rgb565(253, 254, 251), fac);
                }
            } else {
                float f2 = fac * fac * (3.0f - 2.0f * fac);
                c = mixf(rgb565(84, 90, 104), rgb565(245, 248, 252), f2);
                if (w - av < 0.95f) {
                    c = mixf(c, rgb565(252, 253, 255), 0.30f + 0.50f * fac);
                }
            }
            bl_px(&row[x], c, al);
        }
    }
    dirty_seg(p0.x, p0.y, p1.x, p1.y, hw_mid + 4.5f);
}

/* MR-G 红秒针：细针 + 菱形配重 + 高光边 + 投影 + 标脏 */
static void mrg_sec(float ang, float back, float tip)
{
    pt_t pb = polar(ang, -back), pt = polar(ang, tip);
    capsule(ts_fb, pb.x + 1.0f, pb.y + 1.3f, pt.x + 1.0f, pt.y + 1.3f, 0.95f, 0.42f, rgb565(4, 6, 10), 128);
    capsule(ts_fb, pb.x, pb.y, pt.x, pt.y, 0.90f, 0.30f, rgb565(214, 40, 44), 256);
    float a = ang * (CF_PI / 180.0f);
    float ux = fast_sin(a), uy = -mrg_cos(a);
    float vx = mrg_cos(a), vy = fast_sin(a);
    pt_t pc = polar(ang, -back * 0.55f);
    float pts[8] = {pc.x + ux * 5.4f, pc.y + uy * 5.4f, pc.x + vx * 2.7f, pc.y + vy * 2.7f,
                    pc.x - ux * 5.4f, pc.y - uy * 5.4f, pc.x - vx * 2.7f, pc.y - vy * 2.7f};
    poly(ts_fb, pts, 4, rgb565(212, 38, 42), 256);
    capsule(ts_fb, pc.x + ux * 4.2f, pc.y + uy * 4.2f, pc.x - ux * 4.2f, pc.y - uy * 4.2f, 0.55f, 0.55f,
            rgb565(246, 112, 96), 205);
    pt_t p4 = polar(ang, 4.0f), p40 = polar(ang, 40.0f);
    capsule(ts_fb, p4.x, p4.y, p40.x, p40.y, 0.28f, 0.20f, rgb565(250, 150, 130), 179);
    dirty_seg(pb.x, pb.y, pt.x, pt.y, 7.5f);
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
        /* MR-G 月山：小盘针（带投影）→ 分面银色剑针（白夜光芯，自带投影）→ 红秒针 → 轴心 */
        float a24 = (((float)(hh % 24) + (float)mm / 60.0f) / 24.0f) * 360.0f;
        /* 世界时间 = 纽约 UTC-5（本地 UTC+8 → 减 13 小时） */
        int wh = (hh - 13 + 24) % 24;
        float awh = ((float)(wh % 12) + ((float)mm + (float)ss / 60.0f) / 60.0f) * 30.0f;
        float awm = ((float)mm + (float)ss / 60.0f) * 6.0f;
        mrg_subh(MRG_P24X, MRG_P24Y, a24, 3.4f, 15.0f, 1.15f, 0.42f, rgb565(236, 239, 243), true);
        mrg_subh(MRG_PWTX, MRG_PWTY, awm, 3.4f, 17.0f, 0.95f, 0.36f, rgb565(232, 236, 240), true);
        mrg_subh(MRG_PWTX, MRG_PWTY, awh, 3.2f, 11.0f, 1.35f, 0.50f, rgb565(218, 44, 48), true);
        mrg_subh(MRG_P6X, MRG_P6Y, awm, 3.4f, 18.0f, 1.05f, 0.40f, rgb565(234, 237, 241), true);
        mrg_subh(MRG_P6X, MRG_P6Y, awh, 3.2f, 11.5f, 1.25f, 0.48f, rgb565(228, 208, 168), true);
        const float hx[3] = {MRG_P24X, MRG_PWTX, MRG_P6X};
        const float hy[3] = {MRG_P24Y, MRG_PWTY, MRG_P6Y};
        for (int i = 0; i < 3; i++) {
            fill_disc(ts_fb, hx[i] + 0.6f, hy[i] + 0.8f, 2.9f, rgb565(6, 8, 12), 154);
            mrg_sdisc(ts_fb, hx[i], hy[i], 2.7f, rgb565(242, 245, 249), rgb565(110, 116, 126), 5.8f);
            fill_disc(ts_fb, hx[i], hy[i], 1.1f, rgb565(38, 42, 48), 256);
            dirty_disc(hx[i], hy[i], 3.8f);
        }
        mrg_sword(ah, 12.0f, 47.0f, 5.2f, 6.0f, 39.0f, 2.35f, 1.45f, 8.0f);
        mrg_sword(am, 15.0f, 86.0f, 4.4f, 5.0f, 79.0f, 1.95f, 1.15f, 9.5f);
        mrg_sec(as, 22.0f, 93.0f);
        fill_disc(ts_fb, CF_CX + 0.8f, CF_CY + 1.1f, 8.4f, rgb565(4, 5, 9), 141);
        mrg_sdisc(ts_fb, CF_CX, CF_CY, 7.8f, rgb565(242, 245, 249), rgb565(104, 110, 120), 16.8f);
        fill_ring(ts_fb, CF_CX, CF_CY, 5.0f, 5.9f, rgb565(44, 48, 56), 256);
        mrg_sdisc(ts_fb, CF_CX, CF_CY, 4.6f, rgb565(222, 226, 230), rgb565(130, 136, 146), 9.9f);
        fill_disc(ts_fb, CF_CX, CF_CY, 1.8f, rgb565(34, 38, 44), 256);
        dirty_disc(CF_CX, CF_CY, 10.0f);
    }
}
