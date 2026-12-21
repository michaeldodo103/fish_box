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
    FISH_PAT_BEKKO,    /* 别甲锦鲤：白底黑斑 */
    FISH_PAT_CLOWN,    /* 小丑鱼：橙底白环带黑边 */
    FISH_PAT_BLUETANG, /* 蓝吊：宝蓝身 + 深色斑块 + 黄尾 */
    FISH_PAT_SNAPPER,  /* 黄尾笛鲷：银身 + 黄侧线 + 黄尾 */
    FISH_PAT_LION,     /* 狮子鱼：奶白底 + 锈红/暗红竖带 */
    FISH_PAT_BARB,     /* 虎皮鱼：金黄底 + 黑色竖带 */
    FISH_PAT_NEON,     /* 霓虹脂鲤：蓝背 + 亮青侧带 + 后半腹红 */
    FISH_PAT_MEDAKA,   /* 青鳉：青背银腹 */
    FISH_PAT_SPECKLE,  /* 鳕鱼：褐身斑点 + 浅侧线 */
    FISH_PAT_CHAR,     /* 北极红点鲑：深橄榄背 + 稀疏橙红点 + 橙红鳍 */
    FISH_PAT_CAPELIN,  /* 毛鳞鱼：蓝绿背 + 亮银侧带（群游小鱼） */
    FISH_PAT_BARRACUDA,/* 梭鱼：青灰背 + 银侧 + 暗色横带 */
    FISH_PAT_LUMP,     /* 圆鳍鱼：蓝灰圆身 + 深色云斑 + 白腹 */
    FISH_PAT_FLAT,     /* 格陵兰鲽：炭灰扁平身 + 浅灰云斑 + 深色鳍 */
    FISH_PAT_JELLY,    /* 水母：半透明伞盖 + 淡粉边 */
} fish_pat_t;

typedef struct {
    uint16_t w, h;
    float speed;
    uint16_t body, belly, fin;
    uint16_t patch; /* 花纹主色（红白/丹顶的红、墨鲤的白斑等） */
    uint8_t shape;
    uint8_t pat;
    float y_lo, y_hi; /* 期望活动水层（占鱼区纵向 0..1），y_hi<=y_lo 表示全区 */
} fish_spec_t;

#define THEME_MAX_FISH 12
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
    /* 鱼巡游 bbox（水层比例基准；多边形缺省时也作为矩形水域） */
    float fish_xmin, fish_xmax, fish_ymin, fish_ymax;
    /* 鱼巡游水域多边形：x,y 交替的屏幕像素顶点；NULL 用 bbox 矩形。
     * 两种情况都再被圆形屏可见区裁剪（tank_scene.c ts_zone_ok） */
    const float *fish_zone;
    int fish_zone_n;
    /* M3.9 立体感参数（0 关闭；数值为 0..100 的强度百分比） */
    uint16_t fog;     /* 远景水体雾色（RGB565）：远鱼向此色混合，形成纵深 */
    uint8_t glass;    /* 圆形舷窗暗角 + 内壁高光环 */
    uint8_t caustic;  /* 动态焦散光斑（水体光纹缓慢游走） */
    uint8_t rays;     /* 背景顶光光柱（烘焙进静态层，零运行时开销） */
    /* M3.10 纵深增强 */
    void (*draw_fg)(int b256); /* 前景剪影（水草/珊瑚/冰棱/芦苇，画在鱼之后；近景视差 + 柔边遮挡） */
    uint8_t ripple;   /* 顶部水面波光带（透视排布的横向波状亮带，0 关闭） */
} theme_desc_t;

extern const theme_desc_t k_theme_tropical;
extern const theme_desc_t k_theme_chinese;
extern const theme_desc_t k_theme_caribbean;
extern const theme_desc_t k_theme_japanese;
extern const theme_desc_t k_theme_arctic;
