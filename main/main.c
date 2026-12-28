#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "bsp_button.h"
#include "bsp_lcd.h"
#include "bsp_pins.h"
#include "bsp_touch.h"
#include "gesture.h"
#include "tank_assets.h"
#include "tank_render.h"
#include "tank_scene.h"
#include "esp_err.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "fish_box";

/* 圆屏像素半径 180 -> 以 2 倍坐标计，r2 阈值 = (2*180)^2 */
#define R2_LIMIT (4 * LCD_RADIUS_SQ)

typedef enum {
    PAT_IDLE = 0,
    PAT_SOLID,
    PAT_GRAY_H,
    PAT_RGB_RAMP,
    PAT_BARS,
    PAT_CIRCLE,
    PAT_RADIAL,
} pattern_id_t;

typedef struct {
    pattern_id_t pat;
    uint16_t color;
    uint16_t ms;
} test_step_t;

static const test_step_t k_steps[] = {
    {PAT_SOLID, 0xF800, 350}, /* 红 */
    {PAT_SOLID, 0x07E0, 350}, /* 绿 */
    {PAT_SOLID, 0x001F, 350}, /* 蓝 */
    {PAT_SOLID, 0xFFFF, 350}, /* 白 */
    {PAT_SOLID, 0x0000, 350}, /* 黑 */
    {PAT_GRAY_H, 0, 700},     /* 灰阶横向渐变 */
    {PAT_RGB_RAMP, 0, 800},   /* R/G/B 三段通道顺序检查 */
    {PAT_BARS, 0, 900},       /* 8 色彩条（圆外裁剪） */
    {PAT_CIRCLE, 0, 800},     /* 圆形遮罩 + 十字线（对中检查） */
    {PAT_RADIAL, 0, 1000},    /* 径向亮度（圆边检查） */
};

static uint16_t s_band[LCD_H_RES * LCD_BAND_H];
static volatile bool s_selftest_pending;
static volatile bool s_fps_pending;
static volatile int s_fps_frames = 240;

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3));
}

static inline uint16_t pattern_pixel(pattern_id_t pat, uint16_t solid, int x, int y)
{
    int dx = (x << 1) - (LCD_H_RES - 1);
    int dy = (y << 1) - (LCD_V_RES - 1);
    int r2 = dx * dx + dy * dy;
    bool in_circle = r2 <= R2_LIMIT;

    switch (pat) {
    case PAT_IDLE: {
        if (!in_circle) {
            return 0;
        }
        int t = y * 255 / (LCD_V_RES - 1);
        return rgb565((uint8_t)(40 - t * 32 / 255), (uint8_t)(140 - t * 105 / 255),
                      (uint8_t)(200 - t * 115 / 255));
    }
    case PAT_SOLID:
        return in_circle ? solid : 0;
    case PAT_GRAY_H: {
        if (!in_circle) {
            return 0;
        }
        uint8_t v = (uint8_t)(x * 255 / (LCD_H_RES - 1));
        return rgb565(v, v, v);
    }
    case PAT_RGB_RAMP: {
        if (!in_circle) {
            return 0;
        }
        uint8_t v = (uint8_t)(x * 255 / (LCD_H_RES - 1));
        int band = y * 3 / LCD_V_RES;
        if (band == 0) {
            return rgb565(v, 0, 0);
        }
        if (band == 1) {
            return rgb565(0, v, 0);
        }
        return rgb565(0, 0, v);
    }
    case PAT_BARS: {
        static const uint16_t bars[8] = {0xFFFF, 0xFFE0, 0x07FF, 0x07E0,
                                         0xF81F, 0xF800, 0x001F, 0x0000};
        if (!in_circle) {
            return 0;
        }
        return bars[(x * 8) / LCD_H_RES];
    }
    case PAT_CIRCLE: {
        if (!in_circle) {
            return 0;
        }
        if (abs(dx) < 3 || abs(dy) < 3) {
            return 0xF800;
        }
        return 0xFFFF;
    }
    case PAT_RADIAL: {
        if (!in_circle) {
            return 0;
        }
        uint8_t v = (uint8_t)(255 - (r2 * 255) / R2_LIMIT);
        return rgb565((uint8_t)(v * 70 / 255), (uint8_t)(v * 200 / 255), v);
    }
    default:
        return 0;
    }
}

static void render_pattern(pattern_id_t pat, uint16_t color)
{
    if (!bsp_lcd_is_ready()) {
        return;
    }
    for (int y0 = 0; y0 < LCD_V_RES; y0 += LCD_BAND_H) {
        int rows = LCD_V_RES - y0;
        if (rows > LCD_BAND_H) {
            rows = LCD_BAND_H;
        }
        for (int r = 0; r < rows; r++) {
            int y = y0 + r;
            uint16_t *dst = s_band + (size_t)r * LCD_H_RES;
            for (int x = 0; x < LCD_H_RES; x++) {
                dst[x] = pattern_pixel(pat, color, x, y);
            }
        }
        esp_err_t err = bsp_lcd_draw_bitmap(0, y0, LCD_H_RES, rows, s_band, LCD_H_RES);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "draw band y=%d failed: %s", y0, esp_err_to_name(err));
            return;
        }
    }
}

/* 触摸原始寄存器记录环（供串口 tdump 读取，不依赖抓取时间窗口） */
#define TREC_MAX 600
typedef struct {
    uint32_t t_ms;
    uint8_t b[8]; /* 0..5: 从0x01起连续读(gesture,fingers,XH,XL,YH,YL)；6..7: 单独读 0x03/0x04 */
} trec_t;

static trec_t s_trec[TREC_MAX];
static int s_trec_n;
static int s_trec_head;

void app_touch_dump(void)
{
    printf("touch records: %d\n", s_trec_n);
    int start = (s_trec_n < TREC_MAX) ? 0 : s_trec_head;
    int cnt = (s_trec_n < TREC_MAX) ? s_trec_n : TREC_MAX;
    for (int i = 0; i < cnt; i++) {
        const trec_t *r = &s_trec[(start + i) % TREC_MAX];
        uint16_t x = (uint16_t)(((r->b[2] & 0x0F) << 8) | r->b[3]);
        uint16_t y = (uint16_t)(((r->b[4] & 0x0F) << 8) | r->b[5]);
        printf("t=%6u raw=[%02X %02X %02X %02X %02X %02X] xh1=%02X xl1=%02X f=%u x=%3u y=%3u\n",
               (unsigned)r->t_ms, r->b[0], r->b[1], r->b[2], r->b[3], r->b[4], r->b[5],
               r->b[6], r->b[7],
               (unsigned)(r->b[1] & 0x0F), (unsigned)x, (unsigned)y);
    }
}

void app_touch_clear(void)
{
    s_trec_n = 0;
    s_trec_head = 0;
}

static void trec_push(int64_t now_ms, const uint8_t b[6])
{
    trec_t *r = &s_trec[s_trec_head];
    r->t_ms = (uint32_t)now_ms;
    memcpy(r->b, b, 6);
    uint8_t xh = 0, xl = 0;
    bsp_touch_read_reg(0x03, &xh, 1);
    bsp_touch_read_reg(0x04, &xl, 1);
    r->b[6] = xh;
    r->b[7] = xl;
    s_trec_head = (s_trec_head + 1) % TREC_MAX;
    if (s_trec_n < TREC_MAX) {
        s_trec_n++;
    }
}

/* ---------- M3.13 触摸手势：事件动作分发（真实触摸与 gesture sim 共用） ---------- */
static gesture_t s_gest;
static bool s_gest_inited;
static volatile bool s_touch_down;

/* 时钟页 HUD：HH:MM:SS 星期（未校时提示） */
static void show_clock_hud(void)
{
    char buf[32];
    if (ts_time_valid()) {
        int y, mo, d, hh, mm, ss, wd;
        ts_time_civil(&y, &mo, &d, &hh, &mm, &ss, &wd);
        static const char *const wd_s[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
        snprintf(buf, sizeof(buf), "%02d:%02d:%02d %s", hh, mm, ss, wd_s[wd % 7]);
    } else {
        snprintf(buf, sizeof(buf), "时间未设置");
    }
    ts_hud_show(buf);
}

static void on_gesture_event(gesture_event_t ev, float x, float y, int64_t dur_ms)
{
    bool clock = ts_content_is_clock();
    switch (ev) {
    case GEST_TAP:
        if (clock) {
            show_clock_hud();
            ts_touch_release(x, y, 0);
            ESP_LOGI(TAG, "TOUCH tap %lldms -> clock time hud (x=%.0f y=%.0f)", (long long)dur_ms, x, y);
        } else {
            int n = ts_feed(x, y, 3);
            ts_touch_release(x, y, 0);
            ESP_LOGI(TAG, "TOUCH tap %lldms -> feed %d at x=%.0f y=%.0f", (long long)dur_ms, n, x, y);
        }
        break;
    case GEST_DOUBLE_TAP:
        if (clock) {
            ESP_LOGI(TAG, "TOUCH double-tap %lldms -> ignored in clock content", (long long)dur_ms);
            break;
        }
        ts_scare(x, y);
        ts_touch_release(x, y, 4);
        ESP_LOGI(TAG, "TOUCH double-tap %lldms -> scare at x=%.0f y=%.0f", (long long)dur_ms, x, y);
        break;
    case GEST_LONG_PRESS:
        if (clock) {
            ts_clock_style_step(1);
            ts_touch_release(x, y, 2);
            ESP_LOGI(TAG, "TOUCH long press %lldms -> next clock style", (long long)dur_ms);
        } else {
            ts_set_paused(!ts_is_paused());
            ts_touch_release(x, y, 2);
            ESP_LOGI(TAG, "TOUCH long press %lldms -> %s", (long long)dur_ms, ts_is_paused() ? "paused" : "resumed");
        }
        break;
    case GEST_SWIPE_LEFT:
        if (clock) {
            ts_clock_style_step(1);
            ts_touch_release(x, y, 1);
            ESP_LOGI(TAG, "TOUCH swipe LEFT %lldms -> clock style next (at x=%.0f y=%.0f)", (long long)dur_ms, x, y);
        } else {
            ts_bg_step(1);
            ts_touch_release(x, y, 1);
            ESP_LOGI(TAG, "TOUCH swipe LEFT %lldms -> bg next (at x=%.0f y=%.0f)", (long long)dur_ms, x, y);
        }
        break;
    case GEST_SWIPE_RIGHT:
        if (clock) {
            ts_clock_style_step(-1);
            ts_touch_release(x, y, 1);
            ESP_LOGI(TAG, "TOUCH swipe RIGHT %lldms -> clock style prev (at x=%.0f y=%.0f)", (long long)dur_ms, x, y);
        } else {
            ts_bg_step(-1);
            ts_touch_release(x, y, 1);
            ESP_LOGI(TAG, "TOUCH swipe RIGHT %lldms -> bg prev (at x=%.0f y=%.0f)", (long long)dur_ms, x, y);
        }
        break;
    case GEST_SWIPE_UP:
        ts_content_step(1);
        ts_touch_release(x, y, 3);
        ESP_LOGI(TAG, "TOUCH swipe UP %lldms -> content next", (long long)dur_ms);
        break;
    case GEST_SWIPE_DOWN:
        ts_content_step(-1);
        ts_touch_release(x, y, 3);
        ESP_LOGI(TAG, "TOUCH swipe DOWN %lldms -> content prev", (long long)dur_ms);
        break;
    default:
        break;
    }
}

static void touch_poll(void)
{
    if (!bsp_touch_is_ready()) {
        s_touch_down = false;
        return;
    }
    if (!s_gest_inited) {
        gesture_init(&s_gest, NULL);
        s_gest_inited = true;
    }
    bsp_touch_point_t pt;
    static int s_read_errs;
    static bool x_fallback;
    static bool fb_applied;
    if (bsp_touch_read(&pt) != ESP_OK) {
        /* 连续约 1s 读失败（触摸芯片进入待机/总线异常）：释放设备句柄，
         * 交给主循环低频重探测；芯片被摸醒后自动重新初始化接管 */
        if (++s_read_errs >= 25) {
            s_read_errs = 0;
            bsp_touch_release();
            s_touch_down = false;
            ts_touch_release(0.0f, 0.0f, -1); /* 取消触点反馈 */
            gesture_reset(&s_gest);
            ESP_LOGW(TAG, "touch lost (read failed) -> re-probe");
        }
        return;
    }
    s_read_errs = 0;
    bool pressed = pt.pressed;
    s_touch_down = pressed;
    uint16_t x = pt.x;
    uint16_t y = pt.y;
    /* X 通道失效兜底：CST820 空闲后首触可能把 X 恒报 1（Y 正常）。x<=2 时把触点 X 压到
     * 圆屏中线 180，光环/撒食/双击惊鱼/纵向操作仍可用；读到有效 X 自动退出。
     * 兜底生效期间 dx 恒为 0，横向滑动自然无法触发（打日志提示一次）。 */
    if (pressed && x <= 2) {
        if (!x_fallback) {
            x_fallback = true;
            ESP_LOGW(TAG, "touch X stuck at %u -> fallback to x=180 (horizontal swipe disabled)",
                     (unsigned)x);
        }
        x = 180;
    } else if (pressed && x_fallback) {
        x_fallback = false;
        ESP_LOGI(TAG, "touch X restored x=%u (fallback off)", (unsigned)x);
    }
    bool fb_active = pressed && x_fallback;
    if (fb_active != fb_applied) {
        fb_applied = fb_active;
        gesture_reset(&s_gest); /* 兜底切换可能造成 x 跳变，取消当前手势 */
        ts_touch_release(0.0f, 0.0f, -1);
    }
    if (pressed) {
        ts_touch_press((float)x, (float)y); /* 触点光环跟随手指 */
    }

    int64_t now_ms = esp_timer_get_time() / 1000;
    static bool prev = false;
    static uint16_t lx, ly;
    static int64_t last_rec_ms = -1000;
    static int64_t press_ms;
    uint8_t b[7] = {0}; /* 原始帧 0x01..0x07（trec_push 只用前 6 字节） */

    /* 记录：按下期间 变化即记 / 每 100ms 记一次；抬起瞬间记一次（原始帧 0x01..0x06 供 tdump 对照） */
    if ((pressed && (!prev || now_ms - last_rec_ms >= 100 || x != lx || y != ly)) || (!pressed && prev)) {
        if (bsp_touch_read_raw(b) != ESP_OK) {
            memset(b, 0, sizeof(b));
        }
        trec_push(now_ms, b);
        last_rec_ms = now_ms;
    }
    if (pressed && !prev) {
        press_ms = now_ms;
    }
    gesture_event_t ev = gesture_feed(&s_gest, pressed, (float)x, (float)y, now_ms);
    if (ev != GEST_NONE) {
        on_gesture_event(ev, (float)x, (float)y, now_ms - press_ms);
    }
    if (pressed) {
        lx = x;
        ly = y;
    }
    prev = pressed;
}

/* 串口 gesture 诊断：参数与合成事件注入（走同一状态机 + 动作分发） */
void app_gesture_info(void)
{
    gesture_cfg_t c;
    gesture_default_cfg(&c);
    printf("gesture: tap_max=%dpx lock=%dpx commit=%dpx axis_ratio=%d%% long=%dms double=%dms/%dpx rearm=%dms\n",
           c.tap_max_dist, c.lock_dist, c.commit_dist, c.axis_ratio_pct, c.long_ms, c.dbl_ms, c.dbl_dist,
           c.rearm_ms);
    if (s_gest_inited) {
        printf("gesture: state down=%d locked=%d consumed=%d x=%.0f y=%.0f\n", s_gest.down ? 1 : 0,
               s_gest.locked, s_gest.consumed ? 1 : 0, s_gest.x, s_gest.y);
    }
    printf("gesture: sim <tap|double|long|left|right|up|down>; real gestures -> tap/double-tap(scare)/long(pause or clock style)/left-right(bg, or clock style in clock)/up-down(content)\n");
}

void app_gesture_sim(const char *what)
{
    if (!what) {
        return;
    }
    gesture_t g;
    gesture_init(&g, NULL);
    int64_t t = esp_timer_get_time() / 1000;
    float x = 180.0f, y = 180.0f;
    int64_t dur = 0;
    if (strcmp(what, "tap") == 0) {
        gesture_feed(&g, true, x, y, t);
        dur = 120;
        gesture_event_t ev = gesture_feed(&g, false, x, y, t + dur);
        if (ev != GEST_NONE) {
            on_gesture_event(ev, x, y, dur);
        }
    } else if (strcmp(what, "double") == 0) {
        for (int i = 0; i < 2; i++) {
            int64_t tp = t + i * 180;
            gesture_feed(&g, true, x, y, tp);
            dur = 100;
            gesture_event_t ev = gesture_feed(&g, false, x, y, tp + dur);
            if (ev != GEST_NONE) {
                on_gesture_event(ev, x, y, dur);
            }
        }
    } else if (strcmp(what, "long") == 0) {
        gesture_feed(&g, true, x, y, t);
        dur = 2100;
        gesture_event_t ev = gesture_feed(&g, false, x, y, t + dur);
        if (ev != GEST_NONE) {
            on_gesture_event(ev, x, y, dur);
        }
    } else {
        float dx = 0.0f, dy = 0.0f;
        if (strcmp(what, "left") == 0) {
            dx = -1.0f;
        } else if (strcmp(what, "right") == 0) {
            dx = 1.0f;
        } else if (strcmp(what, "up") == 0) {
            dy = -1.0f;
        } else if (strcmp(what, "down") == 0) {
            dy = 1.0f;
        } else {
            printf("gesture sim: unknown '%s' (tap|double|long|left|right|up|down)\n", what);
            return;
        }
        gesture_feed(&g, true, x, y, t);
        gesture_event_t last = GEST_NONE;
        for (int step = 1; step <= 4; step++) {
            float px = x + dx * 20.0f * (float)step;
            float py = y + dy * 20.0f * (float)step;
            int64_t ts = t + 30 * step;
            gesture_event_t ev = gesture_feed(&g, true, px, py, ts);
            if (ev != GEST_NONE) {
                last = ev;
                x = px;
                y = py;
                dur = 30 * step;
                break;
            }
        }
        gesture_feed(&g, false, x, y, t + dur + 20);
        if (last != GEST_NONE) {
            on_gesture_event(last, x, y, dur);
            printf("gesture sim: %s -> %s (%.0f px, %lld ms)\n", what, gesture_event_name(last),
                   (float)(dx != 0.0f ? fabsf(x - 180.0f) : fabsf(y - 180.0f)), (long long)dur);
        } else {
            printf("gesture sim: %s -> no event\n", what);
        }
    }
}

static void run_sprite_demo(int frames, const char *tag)
{
    tr_fps_stats_t st;
    esp_err_t e = tr_fps_demo(frames, &st);
    if (e == ESP_OK) {
        printf("%s: frames=%d avg=%.2fms (%.1f fps) min=%.2f max=%.2f full_flush=%.2fms balls=8\n",
               tag, st.frames, st.avg_ms, st.fps, st.min_ms, st.max_ms, st.full_ms);
    } else {
        printf("%s failed: %s\n", tag, esp_err_to_name(e));
    }
}

static void tank_task(void *arg)
{
    (void)arg;
    const int n_steps = (int)(sizeof(k_steps) / sizeof(k_steps[0]));
    int step_idx = -1;
    int64_t next_ms = 0;
    int64_t last_us = esp_timer_get_time();
    int64_t last_touch_ms = 0;
    int64_t last_yield_ms = 0;

    while (1) {
        /* BOOT 键（GPIO0）：短按撒食，长按 1.2s 切下一主题 */
        bsp_btn_event_t ev = bsp_button_poll();
        if (ev == BSP_BTN_SHORT) {
            if (ts_content_is_clock()) {
                show_clock_hud();
                ESP_LOGI(TAG, "BOOT short -> clock time hud");
            } else {
                int n = ts_feed_auto(4);
                ESP_LOGI(TAG, "BOOT short -> feed %d", n);
            }
        } else if (ev == BSP_BTN_LONG) {
            ts_theme_next();
            ESP_LOGI(TAG, "BOOT long -> next theme");
        }

        int64_t now_us = esp_timer_get_time();
        float dt = (float)(now_us - last_us) / 1000000.0f;
        last_us = now_us;
        if (dt > 0.1f) {
            dt = 0.1f;
        }
        int64_t now_ms = now_us / 1000;

        if (s_fps_pending) {
            s_fps_pending = false;
            run_sprite_demo(s_fps_frames, "fps");
            ts_request_full_redraw();
            last_us = esp_timer_get_time();
        }

        if (s_selftest_pending) {
            s_selftest_pending = false;
            step_idx = 0;
            next_ms = 0;
        }

        if (step_idx >= 0) {
            if (now_ms >= next_ms) {
                if (step_idx < n_steps) {
                    const test_step_t *st = &k_steps[step_idx];
                    render_pattern(st->pat, st->color);
                    next_ms = now_ms + st->ms;
                    step_idx++;
                } else {
                    step_idx = -1;
                    ts_request_full_redraw();
                    last_us = esp_timer_get_time();
                }
            }
        } else if (ts_is_ready()) {
            ts_step(dt);
            tr_flush();
            if (ts_clock_idle()) {
                vTaskDelay(1); /* 时钟页空闲：让出 CPU（约 10 ms 醒一次检查秒变/触摸） */
            }
        } else {
            render_pattern(PAT_IDLE, 0);
            vTaskDelay(pdMS_TO_TICKS(50));
        }

        /* 触摸轮询：空闲 40ms；按住期间 20ms（滑动/光环跟随更跟手） */
        int touch_iv = s_touch_down ? 20 : 40;
        if (now_ms - last_touch_ms >= touch_iv) {
            last_touch_ms = now_ms;
            if (bsp_touch_is_ready()) {
                touch_poll();
            } else {
                /* CST820 空闲 2s 后自动休眠，I2C 不应答直到被触摸唤醒；
                 * 未就绪时低频重试探测，芯片被碰醒后自动接管（无需重新上电） */
                static int64_t last_probe_ms;
                if (now_ms - last_probe_ms >= 300) {
                    last_probe_ms = now_ms;
                    if (bsp_touch_init() == ESP_OK) {
                        ESP_LOGI(TAG, "touch ready (retry) at 0x%02X", bsp_touch_addr());
                    }
                }
            }
        }

        /* 场景主循环自身无阻塞（刷屏为轮询发送），定期让出 1 tick 给 IDLE0 喂任务看门狗 */
        if (now_ms - last_yield_ms >= 250) {
            last_yield_ms = now_ms;
            vTaskDelay(1);
        }
    }
}

void app_request_selftest(void)
{
    s_selftest_pending = true;
}

void app_request_fps(int frames)
{
    if (frames < 10) {
        frames = 10;
    }
    if (frames > 2000) {
        frames = 2000;
    }
    s_fps_frames = frames;
    s_fps_pending = true;
}

void app_print_info(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);

    printf("---- fish_box / M0 ----\n");
    printf("chip      : %s rev v%d.%d, %d core(s), IDF %s\n", CONFIG_IDF_TARGET,
           chip.revision / 100, chip.revision % 100, chip.cores, esp_get_idf_version());
    printf("flash     : %u MB\n", (unsigned)(flash_size / (1024 * 1024)));
    printf("psram     : total %u KB, free %u KB\n",
           (unsigned)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    printf("lcd       : ready=%d, %s, %dx%d RGB565 QSPI\n", bsp_lcd_is_ready() ? 1 : 0,
           bsp_lcd_driver_name(), LCD_H_RES, LCD_V_RES);
    printf("lcd pins  : SCK=IO%d CS=IO%d D0=IO%d D1=IO%d D2=IO%d D3=IO%d (3V3/GND)\n",
           PIN_LCD_SCK, PIN_LCD_CS, PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3);
    printf("touch     : ready=%d, addr=0x%02X, SDA=IO%d SCL=IO%d\n", bsp_touch_is_ready() ? 1 : 0,
           bsp_touch_addr(), PIN_TOUCH_SDA, PIN_TOUCH_SCL);
    printf("render    : ready=%d, fb 360x360 RGB565 in PSRAM, dirty-band flush\n", tr_is_ready() ? 1 : 0);
    {
        ts_stats_t ts;
        ts_get_stats(&ts);
        printf("scene     : ready=%d, fish=%d bubbles=%d weeds=%d, tod=%.2f day=%.0fs fps=%.1f food=%d eaten=%d paused=%d\n",
               ts_is_ready() ? 1 : 0, ts.fish, ts.bubbles, ts.weeds, ts.tod, ts.day_sec, ts.fps, ts.food,
               ts.eaten, ts.paused);
        printf("theme     : [%d/%d] %s (%s), bg=%s, rotate=%.0fs %s\n", ts.theme_idx,
               ts_theme_count(), ts.theme, ts_theme_name(ts.theme_idx), ts_theme_bg(ts.theme_idx),
               ts.rotate_sec, ts.rotate_enabled ? "on" : "off");
    }
    printf("input     : BOOT=IO%d ready=%d (short=feed/clock time hud, long=next bg); touch tap=feed/clock time hud, double-tap=scare(aquarium), left/right=bg(aquarium)/clock style(clock), up/down=content, long2s=pause(aquarium)/next clock style\n",
           PIN_BUTTON_BOOT, bsp_button_is_ready() ? 1 : 0);
    printf("assets    : ready=%d, count=%d (%s)\n", ta_is_ready() ? 1 : 0, ta_count(),
           ta_is_ready() ? "AQAS" : "none");
    printf("------------------------\n");
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_LOGI(TAG, "fish_box M0 boot (IDF %s)", esp_get_idf_version());

    err = bsp_lcd_init();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "LCD ready: %s", bsp_lcd_driver_name());
    } else {
        ESP_LOGE(TAG, "LCD init failed: %s (check 3V3/GND, CS=IO16, SCK=IO6, D0~D3)", esp_err_to_name(err));
    }

    err = bsp_touch_init();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "touch ready at 0x%02X", bsp_touch_addr());
    } else {
        ESP_LOGW(TAG, "touch not ready: %s (type 'scan' to list I2C devices)", esp_err_to_name(err));
    }

    err = bsp_button_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "BOOT button init failed: %s", esp_err_to_name(err));
    }

    err = ta_init();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "assets ready: %d asset(s)", ta_count());
    } else {
        ESP_LOGW(TAG, "assets not loaded: %s (themes fall back to procedural bg)", esp_err_to_name(err));
    }

    err = tr_init();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "render ready (M1 framebuffer + dirty band flush)");
    } else {
        ESP_LOGE(TAG, "render init failed: %s", esp_err_to_name(err));
    }

    err = ts_init();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "tank scene ready (themes: %d)", ts_theme_count());
    } else {
        ESP_LOGE(TAG, "scene init failed: %s", esp_err_to_name(err));
    }

    s_selftest_pending = false; /* 上电直接进入水族箱；自检图样改用串口 selftest */
    xTaskCreate(tank_task, "tank", 4096, NULL, 5, NULL);

    console_start_repl();
}
