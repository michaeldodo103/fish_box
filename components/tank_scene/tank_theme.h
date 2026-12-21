#pragma once

#include <stdint.h>

/* P1 主题描述：每个主题提供一张表 + 少量绘制钩子，引擎只管昼夜/脏区/推屏 */

/* 编译期 RGB888 → RGB565（静态主题表里用） */
#define TS_RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

typedef enum {
    FISH_SHAPE_SPINDLE = 0, /* 热带纺锤形鱼（叉尾） */
    FISH_SHAPE_KOI,         /* 锦鲤：长身大尾 */
    FISH_SHAPE_OVAL,        /* 圆身礁鱼（小丑/蓝吊/笛鲷），扇尾 */
    FISH_SHAPE_SLIM,        /* 细长小鱼（青鳉/鳕鱼/红点鲑） */
    FISH_SHAPE_JELLY,       /* 水母：伞盖 + 触须 */
} fish_shape_t;

typedef enum {
    FISH_PAT_PLAIN = 0,
    FISH_PAT_KOHACU,   /* 红白 */
    FISH_PAT_TANCHO,   /* 丹顶 */
    FISH_PAT_GOLD,     /* 黄金 */
    FISH_PAT_INK,      /* 墨鲤 */
    FISH_PAT_CLOWN,    /* 小丑鱼：橙底白环带黑边 */
    FISH_PAT_BLUETANG, /* 蓝吊：宝蓝身 + 深色斑块 + 黄尾 */
    FISH_PAT_SNAPPER,  /* 黄尾笛鲷：银身 + 黄侧线 + 黄尾 */
    FISH_PAT_MEDAKA,   /* 青鳉：青背银腹 */
    FISH_PAT_SPECKLE,  /* 鳕鱼：褐身斑点 + 浅侧线 */
    FISH_PAT_CHAR,     /* 北极红点鲑：橄榄背红点 + 橙红鳍 */
    FISH_PAT_JELLY,    /* 水母：半透明伞盖 + 淡粉边 */
} fish_pat_t;

typedef struct {
    uint16_t w, h;
    float speed;
    uint16_t body, belly, fin;
    uint16_t patch; /* 花纹主色（红白/丹顶的红、墨鲤的白斑等） */
    uint8_t shape;
    uint8_t pat;
} fish_spec_t;

#define THEME_MAX_FISH 8
#define THEME_MAX_BUB  16

typedef struct theme_desc {
    const char *id;   /* ascii id，串口切换用 */
    const char *name; /* 中文名 */
    const char *bg_asset; /* 非 NULL：静态层来自 assets 分区位图；NULL：程序化 */
    void (*build_bg)(int lvl); /* 按亮度档 0..31 重建 ts_bg */
    void (*init)(void);        /* 切换主题时重置本主题的道具状态 */
    void (*draw_plants)(int b256);
    float (*bubble_floor)(float x); /* 气泡从哪条线生成；NULL 默认 294 */
    const fish_spec_t *fish;
    int n_fish;
    int n_bubbles;
    int n_plants;
    /* 鱼巡游中心点安全区（水墨底图要把鱼限制在水面/水域内，避免游到远山上） */
    float fish_xmin, fish_xmax, fish_ymin, fish_ymax;
} theme_desc_t;

extern const theme_desc_t k_theme_tropical;
extern const theme_desc_t k_theme_chinese;
extern const theme_desc_t k_theme_caribbean;
extern const theme_desc_t k_theme_japanese;
extern const theme_desc_t k_theme_arctic;
