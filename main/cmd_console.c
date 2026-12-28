#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "bsp_button.h"
#include "bsp_lcd.h"
#include "tank_render.h"
#include "tank_scene.h"
#include "bsp_touch.h"
#include "esp_console.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "console";

static int cmd_id(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    app_print_info();
    return 0;
}

static int cmd_selftest(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    app_request_selftest();
    printf("selftest: scheduled (5 solids, gray, rgb ramp, bars, circle, radial)\n");
    return 0;
}

static int cmd_scan(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (!bsp_touch_is_ready()) {
        bsp_touch_init(); /* 确保总线已创建（未识别到触摸时也会建总线） */
    }
    uint8_t addrs[16];
    int n = bsp_touch_scan(addrs, 16);
    printf("i2c scan: %d device(s)\n", n);
    for (int i = 0; i < n && i < 16; i++) {
        printf("  0x%02X\n", addrs[i]);
    }
    return 0;
}

static int cmd_touch(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (!bsp_touch_is_ready()) {
        esp_err_t err = bsp_touch_init();
        if (err != ESP_OK) {
            printf("touch not ready (%s), run 'scan'\n", esp_err_to_name(err));
            return 1;
        }
    }
    printf("waiting up to 3s for a touch...\n");
    bsp_touch_point_t pt;
    for (int i = 0; i < 150; i++) {
        if (bsp_touch_read(&pt) == ESP_OK && pt.pressed) {
            printf("touch x=%u y=%u gesture=0x%02X\n", pt.x, pt.y, pt.gesture);
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    printf("no touch within 3s\n");
    return 1;
}

static int cmd_traw(int argc, char **argv)
{
    int secs = 8;
    if (argc > 1) {
        secs = atoi(argv[1]);
        if (secs < 1) {
            secs = 8;
        }
        if (secs > 60) {
            secs = 60;
        }
    }
    if (!bsp_touch_is_ready()) {
        esp_err_t err = bsp_touch_init();
        if (err != ESP_OK) {
            printf("touch not ready (%s), run 'scan'\n", esp_err_to_name(err));
            return 1;
        }
    }
    printf("dump regs 0x01..0x07 for %ds (touch now)...\n", secs);
    int64_t t0 = esp_timer_get_time() / 1000;
    int64_t last = 0;
    uint8_t prev[6] = {0};
    int sent = 0;
    int rerr = 0;
    while (esp_timer_get_time() / 1000 - t0 < (int64_t)secs * 1000) {
        uint8_t b[6];
        esp_err_t err = bsp_touch_read_reg(0x01, b, sizeof(b));
        if (err == ESP_OK) {
            int64_t now = esp_timer_get_time() / 1000;
            if (memcmp(b, prev, 6) != 0 || (b[1] && now - last > 100)) {
                /* 单字节逐个读 0x02..0x06，和批量读对照看是否错位 */
                uint8_t sb[5] = {0};
                for (int i = 0; i < 5; i++) {
                    bsp_touch_read_reg((uint8_t)(0x02 + i), &sb[i], 1);
                }
                unsigned x = ((unsigned)(b[2] & 0x0F) << 8) | b[3];
                unsigned y = ((unsigned)(b[4] & 0x0F) << 8) | b[5];
                printf("traw t=%4lld g=%02X f=%02X x=%u y=%u ev=%u raw=[%02X %02X %02X %02X %02X %02X] single=[%02X %02X %02X %02X %02X]\n",
                       (long long)(now - t0), b[0], b[1], x, y, (unsigned)(b[2] >> 6),
                       b[0], b[1], b[2], b[3], b[4], b[5], sb[0], sb[1], sb[2], sb[3], sb[4]);
                memcpy(prev, b, 6);
                last = now;
                sent++;
            }
        } else {
            rerr++;
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    printf("traw done (%d lines, %d err)\n", sent, rerr);
    return 0;
}

static int cmd_fps(int argc, char **argv)
{
    int frames = 240;
    if (argc > 1) {
        frames = atoi(argv[1]);
        if (frames < 10) {
            frames = 240;
        }
        if (frames > 2000) {
            frames = 2000;
        }
    }
    app_request_fps(frames);
    printf("fps: scheduled %d frames (8 moving sprites on gradient, dirty-band flush)\n", frames);
    return 0;
}

static int cmd_demo(int argc, char **argv)
{
    int secs = 20;
    if (argc > 1) {
        secs = atoi(argv[1]);
        if (secs < 3) {
            secs = 20;
        }
        if (secs > 60) {
            secs = 60;
        }
    }
    app_request_fps(secs * 30);
    printf("demo: scheduled ~%d s of 8 moving sprites (watch screen)\n", secs);
    return 0;
}

static int cmd_treg(int argc, char **argv)
{
    if (!bsp_touch_is_ready()) {
        if (bsp_touch_init() != ESP_OK) {
            printf("touch not ready\n");
            return 1;
        }
    }
    if (argc < 2) {
        printf("usage: treg <reg> [val]  (0x.. or decimal; with val = write then read back)\n");
        return 1;
    }
    long reg = strtol(argv[1], NULL, 0);
    if (reg < 0 || reg > 0xFF) {
        printf("reg out of range 0..0xFF\n");
        return 1;
    }
    if (argc >= 3) {
        long val = strtol(argv[2], NULL, 0);
        esp_err_t err = bsp_touch_write_reg((uint8_t)reg, (uint8_t)(val & 0xFF));
        printf("write 0x%02X <- 0x%02X : %s\n", (unsigned)reg, (unsigned)(val & 0xFF),
               err == ESP_OK ? "ok" : esp_err_to_name(err));
    }
    uint8_t v = 0;
    esp_err_t err = bsp_touch_read_reg((uint8_t)reg, &v, 1);
    if (err != ESP_OK) {
        printf("read 0x%02X failed: %s\n", (unsigned)reg, esp_err_to_name(err));
        return 1;
    }
    printf("reg 0x%02X = 0x%02X (%u)\n", (unsigned)reg, v, v);
    return 0;
}

static int cmd_tregs(int argc, char **argv)
{
    if (!bsp_touch_is_ready()) {
        if (bsp_touch_init() != ESP_OK) {
            printf("touch not ready\n");
            return 1;
        }
    }
    int start = argc > 1 ? (int)strtol(argv[1], NULL, 0) : 0;
    int count = argc > 2 ? (int)strtol(argv[2], NULL, 0) : 256;
    if (start < 0) {
        start = 0;
    }
    if (count < 1) {
        count = 1;
    }
    if (start > 255) {
        printf("start out of range\n");
        return 1;
    }
    if (start + count > 256) {
        count = 256 - start;
    }
    for (int i = 0; i < count; i++) {
        int r = start + i;
        if ((r & 15) == 0) {
            printf("%02X:", r);
        }
        uint8_t v = 0;
        esp_err_t err = bsp_touch_read_reg((uint8_t)r, &v, 1);
        if (err == ESP_OK) {
            printf(" %02X", v);
        } else {
            printf(" --");
        }
        if ((r & 15) == 15 || i == count - 1) {
            printf("\n");
        }
    }
    return 0;
}

/* 诊断：按官方 esp_lcd_touch_ft5x06 组件的初始化序列写阈值寄存器组 0x80..0x89 */
static int cmd_tinitft(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (!bsp_touch_is_ready()) {
        if (bsp_touch_init() != ESP_OK) {
            printf("touch not ready\n");
            return 1;
        }
    }
    static const uint8_t seq[][2] = {
        {0x80, 70}, {0x81, 60}, {0x82, 16}, {0x83, 60}, {0x84, 10}, {0x85, 20},
        {0x87, 2},  {0x88, 12}, {0x89, 40},
    };
    int ok = 0;
    for (size_t i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
        esp_err_t err = bsp_touch_write_reg(seq[i][0], seq[i][1]);
        uint8_t rb = 0;
        esp_err_t rerr = bsp_touch_read_reg(seq[i][0], &rb, 1);
        printf("ft5x06 init: 0x%02X <- %u (%s), readback %s0x%02X\n", seq[i][0], seq[i][1],
               err == ESP_OK ? "ok" : esp_err_to_name(err), rerr == ESP_OK ? "" : "ERR ", rb);
        if (err == ESP_OK) {
            ok++;
        }
    }
    printf("ft5x06 init done: %d/%u ok\n", ok, (unsigned)(sizeof(seq) / sizeof(seq[0])));
    return 0;
}

static int cmd_render(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: render on|off  (off: stop scene drawing/flush, screen stays static)\n");
        return 1;
    }
    bool on = strcmp(argv[1], "on") == 0;
    ts_set_render(on);
    printf("render %s\n", on ? "on" : "off");
    return 0;
}

static int cmd_tdump(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    app_touch_dump();
    return 0;
}

static int cmd_tclear(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    app_touch_clear();
    printf("touch records cleared\n");
    return 0;
}

static int cmd_scene(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    ts_stats_t st;
    ts_get_stats(&st);
    tr_flush_stats_t fs;
    tr_get_flush_stats(&fs);
    printf("scene: fps=%.1f tod=%.3f (0=midnight 0.5=noon) level=%d/31 day=%.0fs fish=%d bubbles=%d weeds=%d theme=%d:%s rotate=%.0fs/%s food=%d eaten=%d paused=%d content=%d:%s style=%d:%s time=%02d:%02d:%02d valid=%d ctod=%s bakes=%d\n",
           st.fps, st.tod, st.level, st.day_sec, st.fish, st.bubbles, st.weeds, st.theme_idx,
           st.theme, st.rotate_sec, st.rotate_enabled ? "on" : "off", st.food, st.eaten, st.paused, st.content_idx,
           st.content, st.clock_style_idx, st.clock_style, st.clk_hh, st.clk_mm, st.clk_ss, st.time_valid,
           st.ctod ? "on" : "off", st.clk_bakes);
    printf("perf : step=%.2fms flush=%.2fms calls=%d push=%u px (%.0f%% of 360x360)\n",
           st.step_ms, fs.ms, fs.calls, (unsigned)fs.px,
           (float)fs.px * 100.0f / (float)(LCD_H_RES * LCD_V_RES));
    {
        printf("phase: restore=%.2f weeds=%.2f bubbles=%.2f fish=%.2f ripple=%.2f fg=%.2f bg=%.2f ms (bg_builds=%d)\n",
               st.p_restore, st.p_weeds, st.p_bubbles, st.p_fish, st.p_ripple, st.p_fg, st.p_bg, st.bg_builds);
        printf("lcd  : last flush win=%.2f swap=%.2f tx=%.2f wait=%.2f (isr=%.2f wake=%.2f) ms\n",
               fs.win_ms, fs.swap_ms, fs.tx_ms, fs.wait_ms, fs.isr_ms, fs.wake_ms);
    }
    return 0;
}

static int cmd_tod(int argc, char **argv)
{
    if (argc > 1) {
        ts_set_tod((float)atof(argv[1]));
    }
    ts_stats_t st;
    ts_get_stats(&st);
    printf("tod=%.3f level=%d/31 (0=midnight 0.5=noon)\n", st.tod, st.level);
    return 0;
}

static int cmd_day(int argc, char **argv)
{
    if (argc > 1) {
        ts_set_day_seconds((float)atof(argv[1]));
    }
    ts_stats_t st;
    ts_get_stats(&st);
    printf("day=%.0fs (10..86400, one virtual day in real seconds)\n", st.day_sec);
    return 0;
}

static int cmd_theme(int argc, char **argv)
{
    ts_stats_t st;
    ts_get_stats(&st);
    int n = ts_theme_count();
    if (argc == 1) {
        printf("backgrounds: %d (active=[%d] %s, rotate=%.0fs/%s)\n", n, st.theme_idx, st.theme,
               st.rotate_sec, st.rotate_enabled ? "on" : "off");
        for (int i = 0; i < n; i++) {
            printf("  [%d] %-9s %s  bg=%s%s\n", i, ts_theme_id(i), ts_theme_name(i),
                   ts_theme_bg(i), (i == st.theme_idx) ? " *" : "");
        }
        return 0;
    }
    const char *a = argv[1];
    if (strcmp(a, "next") == 0) {
        ts_theme_next();
        printf("theme: switching to next\n");
        return 0;
    }
    int idx = -1;
    char *end = NULL;
    long v = strtol(a, &end, 10);
    if (*a && end && *end == '\0') {
        idx = (int)v;
    } else {
        idx = ts_theme_find(a);
    }
    if (idx < 0 || idx >= n) {
        printf("theme: unknown '%s' (0..%d or 'theme' to list)\n", a, n - 1);
        return 1;
    }
    esp_err_t err = ts_set_theme(idx);
    if (err != ESP_OK) {
        printf("theme: switch failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("theme: switching to [%d] %s (%s)\n", idx, ts_theme_id(idx), ts_theme_name(idx));
    return 0;
}

static int cmd_rotate(int argc, char **argv)
{
    ts_stats_t st;
    ts_get_stats(&st);
    if (argc > 1) {
        const char *a = argv[1];
        if (strcmp(a, "off") == 0 || strcmp(a, "0") == 0) {
            ts_set_rotation(0.0f, false);
        } else {
            float sec = (float)atof(a);
            if (sec <= 0.0f) {
                printf("rotate: invalid interval '%s' (use seconds or 'off')\n", a);
                return 1;
            }
            ts_set_rotation(sec, true);
        }
        ts_get_stats(&st);
    }
    printf("rotate: %s, interval=%.0fs (5..86400, 'rotate <sec>' / 'rotate off')\n",
           st.rotate_enabled ? "on" : "off", st.rotate_sec);
    return 0;
}

static int cmd_feed(int argc, char **argv)
{
    int made;
    if (argc >= 3) {
        float x = (float)atof(argv[1]);
        float y = (float)atof(argv[2]);
        int n = (argc > 3) ? atoi(argv[3]) : 4;
        made = ts_feed(x, y, n);
    } else {
        int n = (argc > 1) ? atoi(argv[1]) : 4;
        made = ts_feed_auto(n);
    }
    ts_stats_t st;
    ts_get_stats(&st);
    printf("feed: spawned %d, active=%d, eaten=%d\n", made, st.food, st.eaten);
    return made > 0 ? 0 : 1;
}

static int cmd_scare(int argc, char **argv)
{
    float x = (argc >= 3) ? (float)atof(argv[1]) : 180.0f;
    float y = (argc >= 3) ? (float)atof(argv[2]) : 170.0f;
    ts_scare(x, y);
    printf("scare: fish scatter from %.0f,%.0f for ~2.4s\n", x, y);
    return 0;
}

/* 诊断：模拟触摸反馈（调外观/测开销）：tfx [x y kind]；kind 0=点按 1=滑动 2=长按，缺省 0 */
static int cmd_tfx(int argc, char **argv)
{
    float x = (argc >= 3) ? (float)atof(argv[1]) : 180.0f;
    float y = (argc >= 3) ? (float)atof(argv[2]) : 180.0f;
    int kind = (argc >= 4) ? atoi(argv[3]) : 0;
    if (kind < 0 || kind > 4) {
        kind = 0;
    }
    ts_touch_press(x, y);
    ts_touch_release(x, y, kind);
    printf("tfx: ripple at %.0f,%.0f kind=%d (0=tap 1=bg 2=long 3=content 4=scare)\n", x, y, kind);
    return 0;
}

static int cmd_bg(int argc, char **argv)
{
    return cmd_theme(argc, argv);
}

static int cmd_content(int argc, char **argv)
{
    int n = ts_content_count();
    if (argc == 1) {
        int cur = ts_content_idx();
        printf("contents: %d (active=[%d] %s)\n", n, cur, ts_content_id(cur));
        for (int i = 0; i < n; i++) {
            printf("  [%d] %-8s %s%s\n", i, ts_content_id(i), ts_content_name(i), i == cur ? " *" : "");
        }
        return 0;
    }
    const char *a = argv[1];
    if (strcmp(a, "next") == 0) {
        ts_content_step(1);
        printf("content: switching to next\n");
        return 0;
    }
    if (strcmp(a, "prev") == 0) {
        ts_content_step(-1);
        printf("content: switching to prev\n");
        return 0;
    }
    int idx = -1;
    char *end = NULL;
    long v = strtol(a, &end, 10);
    if (*a && end && *end == '\0') {
        idx = (int)v;
    } else {
        idx = ts_content_find(a);
    }
    if (idx < 0 || idx >= n) {
        printf("content: unknown '%s' (0..%d or 'content' to list)\n", a, n - 1);
        return 1;
    }
    esp_err_t err = ts_content_set(idx);
    if (err != ESP_OK) {
        printf("content: switch failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("content: switching to [%d] %s (%s)\n", idx, ts_content_id(idx), ts_content_name(idx));
    return 0;
}

static int cmd_clock(int argc, char **argv)
{
    int n = ts_clock_style_count();
    if (argc == 1 || (strcmp(argv[1], "style") == 0 && argc == 2)) {
        ts_stats_t st;
        ts_get_stats(&st);
        char tbuf[48];
        ts_time_format(tbuf, sizeof(tbuf));
        printf("clock: content=%d:%s style=[%d]%s:%s time='%s' valid=%d ctod=%s\n", st.content_idx, st.content,
               st.clock_style_idx, ts_clock_style_id(st.clock_style_idx), ts_clock_style_name(st.clock_style_idx),
               tbuf, st.time_valid, ts_clock_tod_sync() ? "on" : "off");
        for (int i = 0; i < n; i++) {
            printf("  [%d] %-14s %s%s\n", i, ts_clock_style_id(i), ts_clock_style_name(i),
                   i == st.clock_style_idx ? " *" : "");
        }
        return 0;
    }
    if (strcmp(argv[1], "style") == 0) {
        const char *a = argv[2];
        if (strcmp(a, "next") == 0) {
            ts_clock_style_step(1);
            printf("clock: style -> next\n");
            return 0;
        }
        if (strcmp(a, "prev") == 0) {
            ts_clock_style_step(-1);
            printf("clock: style -> prev\n");
            return 0;
        }
        int idx = -1;
        char *end = NULL;
        long v = strtol(a, &end, 10);
        if (*a && end && *end == '\0') {
            idx = (int)v;
        } else {
            for (int i = 0; i < n; i++) {
                if (strcmp(ts_clock_style_id(i), a) == 0) {
                    idx = i;
                    break;
                }
            }
        }
        if (idx < 0 || idx >= n) {
            printf("clock: unknown style '%s' (0..%d or 'clock' to list)\n", a, n - 1);
            return 1;
        }
        esp_err_t err = ts_clock_style_set(idx);
        if (err != ESP_OK) {
            printf("clock: style switch failed: %s\n", esp_err_to_name(err));
            return 1;
        }
        printf("clock: style switching to [%d] %s (%s)\n", idx, ts_clock_style_id(idx), ts_clock_style_name(idx));
        return 0;
    }
    if (strcmp(argv[1], "tod") == 0) {
        if (argc < 3) {
            printf("clock tod sync: %s (use 'clock tod on|off')\n", ts_clock_tod_sync() ? "on" : "off");
            return 0;
        }
        const char *a = argv[2];
        if (strcmp(a, "on") == 0 || strcmp(a, "1") == 0) {
            ts_clock_set_tod_sync(true);
        } else if (strcmp(a, "off") == 0 || strcmp(a, "0") == 0) {
            ts_clock_set_tod_sync(false);
        } else {
            printf("clock tod: use on|off\n");
            return 1;
        }
        printf("clock tod sync: %s\n", ts_clock_tod_sync() ? "on" : "off");
        return 0;
    }
    printf("clock: use 'clock', 'clock style [idx|id|next|prev]', 'clock tod on|off'\n");
    return 1;
}

static int cmd_time(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "set") == 0) {
        bool ok = false;
        if (argc == 3) {
            char *end = NULL;
            long long v = strtoll(argv[2], &end, 10);
            if (*argv[2] && end && *end == '\0') {
                ok = ts_time_set_epoch((int64_t)v);
            } else {
                printf("time set: invalid epoch '%s' (use 'time set <epoch>' or 'time set YYYY-MM-DD HH:MM:SS')\n",
                       argv[2]);
                return 1;
            }
        } else if (argc >= 4) {
            int Y, M, D, h, m, s;
            if (sscanf(argv[2], "%d-%d-%d", &Y, &M, &D) == 3 && sscanf(argv[3], "%d:%d:%d", &h, &m, &s) == 3) {
                ok = ts_time_set_local(Y, M, D, h, m, s);
            }
        } else {
            printf("time set: use 'time set <epoch>' or 'time set YYYY-MM-DD HH:MM:SS'\n");
            return 1;
        }
        if (!ok) {
            printf("time set: failed (bad value or out of range)\n");
            return 1;
        }
    }
    char tbuf[48];
    bool v = ts_time_format(tbuf, sizeof(tbuf));
    printf("time: %s valid=%d epoch=%lld (local clock UTC+8)\n", tbuf, v ? 1 : 0, (long long)ts_time_now());
    return 0;
}

static int cmd_gesture(int argc, char **argv)
{
    if (argc == 1) {
        app_gesture_info();
        return 0;
    }
    if (strcmp(argv[1], "sim") == 0 && argc >= 3) {
        app_gesture_sim(argv[2]);
        return 0;
    }
    if (strcmp(argv[1], "hud") == 0) {
        ts_hud_show(argc >= 3 ? argv[2] : "背景 3/5 日式");
        printf("hud: shown\n");
        return 0;
    }
    printf("gesture: use 'gesture', 'gesture sim <tap|double|long|left|right|up|down>', 'gesture hud [text]' (clock: long=next style, tap=time hud, up/down=content)\n");
    return 0;
}

static int cmd_pause(int argc, char **argv)
{
    if (argc > 1) {
        const char *a = argv[1];
        if (strcmp(a, "on") == 0 || strcmp(a, "1") == 0) {
            ts_set_paused(true);
        } else if (strcmp(a, "off") == 0 || strcmp(a, "0") == 0) {
            ts_set_paused(false);
        } else if (strcmp(a, "toggle") == 0) {
            ts_set_paused(!ts_is_paused());
        } else {
            printf("pause: use 'pause' / 'pause on' / 'pause off'\n");
            return 1;
        }
    } else {
        ts_set_paused(!ts_is_paused());
    }
    printf("pause: %s\n", ts_is_paused() ? "on (fish/bubbles/food/clock frozen)" : "off");
    return 0;
}

static int cmd_cfg(int argc, char **argv)
{
    if (argc > 1) {
        if (strcmp(argv[1], "reset") == 0) {
            ts_cfg_reset();
            printf("cfg: nvs erased, defaults restored (theme 0, tod 0.42, day 600s, rotate 600s on, content aquarium, style 0, ctod on, time unset)\n");
            return 0;
        }
        printf("cfg: unknown '%s' (use 'cfg' or 'cfg reset')\n", argv[1]);
        return 1;
    }
    ts_stats_t st;
    ts_get_stats(&st);
    printf("cfg: nvs 'fishbox' (auto-saved on change) theme=%d:%s tod=%.3f day=%.0fs rotate=%.0fs/%s content=%d:%s style=%d:%s ctod=%s\n",
           st.theme_idx, st.theme, st.tod, st.day_sec, st.rotate_sec, st.rotate_enabled ? "on" : "off",
           st.content_idx, st.content, st.clock_style_idx, st.clock_style, st.ctod ? "on" : "off");
    printf("     use 'cfg reset' to erase nvs and restore defaults\n");
    return 0;
}

static int cmd_key(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    uint32_t sn = 0, ln = 0;
    bsp_button_counters(&sn, &ln);
    printf("boot: ready=%d level=%d (0=pressed) short=%u long=%u\n", bsp_button_is_ready() ? 1 : 0,
           bsp_button_level(), (unsigned)sn, (unsigned)ln);
    return 0;
}

static const esp_console_cmd_t s_cmds[] = {
    {.command = "id", .help = "Print chip / flash / psram / lcd / touch info", .func = &cmd_id},
    {.command = "selftest", .help = "Run LCD test patterns", .func = &cmd_selftest},
    {.command = "scan", .help = "Scan I2C bus (touch)", .func = &cmd_scan},
    {.command = "touch", .help = "Wait up to 3s for a touch and print x,y", .func = &cmd_touch},
    {.command = "traw", .help = "Dump touch regs: traw [secs] (1..60, default 8)", .func = &cmd_traw},
    {.command = "treg", .help = "Read/write a touch register: treg <reg> [val]", .func = &cmd_treg},
    {.command = "tregs", .help = "Dump touch registers: tregs [start] [count]", .func = &cmd_tregs},
    {.command = "tinitft", .help = "Write official FT5x06 init regs 0x80..0x89 (diagnostic)", .func = &cmd_tinitft},
    {.command = "render", .help = "Diagnostic: render on|off (freeze display refresh)", .func = &cmd_render},
    {.command = "tdump", .help = "Print recorded touch raw samples", .func = &cmd_tdump},
    {.command = "tclear", .help = "Clear recorded touch samples", .func = &cmd_tclear},
    {.command = "fps", .help = "Run M1 fps test: fps [frames=240]", .func = &cmd_fps},
    {.command = "demo", .help = "Show sprite demo for a while: demo [secs=20]", .func = &cmd_demo},
    {.command = "scene", .help = "Print M2 aquarium stats (fps/tod/level)", .func = &cmd_scene},
    {.command = "tod", .help = "Set virtual time of day: tod [0..1] (0=midnight 0.5=noon)", .func = &cmd_tod},
    {.command = "day", .help = "Set virtual day length in seconds: day [10..86400]", .func = &cmd_day},
    {.command = "theme", .help = "List/switch tank backgrounds (alias: bg): theme [idx|id|next]", .func = &cmd_theme},
    {.command = "bg", .help = "Background alias of theme: bg [idx|id|next]", .func = &cmd_bg},
    {.command = "content", .help = "Switch content (aquarium/clock): content [idx|id|next|prev]", .func = &cmd_content},
    {.command = "clock", .help = "Clock face: clock [style [idx|id|next|prev]|tod on|off]", .func = &cmd_clock},
    {.command = "time", .help = "Show/set clock: time | time set <epoch> | time set YYYY-MM-DD HH:MM:SS", .func = &cmd_time},
    {.command = "gesture", .help = "Gesture info/sim: gesture [sim <tap|double|long|left|right|up|down>|hud [text]]", .func = &cmd_gesture},
    {.command = "rotate", .help = "Auto background rotation: rotate [sec|off] (default 600s)", .func = &cmd_rotate},
    {.command = "feed", .help = "Drop food: feed [n] or feed x y [n]", .func = &cmd_feed},
    {.command = "scare", .help = "Scare fish away: scare [x y]", .func = &cmd_scare},
    {.command = "tfx", .help = "Touch feedback test: tfx [x y] [kind 0..4]", .func = &cmd_tfx},
    {.command = "pause", .help = "Pause/resume animation: pause [on|off]", .func = &cmd_pause},
    {.command = "cfg", .help = "Show/reset NVS settings: cfg [reset]", .func = &cmd_cfg},
    {.command = "key", .help = "Show BOOT pin level and event counters", .func = &cmd_key},
};

void console_start_repl(void)
{
    for (size_t i = 0; i < sizeof(s_cmds) / sizeof(s_cmds[0]); i++) {
        esp_err_t err = esp_console_cmd_register(&s_cmds[i]);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "register '%s' failed: %s", s_cmds[i].command, esp_err_to_name(err));
        }
    }
    esp_console_register_help_command();

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.prompt = "fishbox>";
    repl_cfg.max_cmdline_length = 128;

    esp_console_dev_uart_config_t hw_cfg = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    esp_err_t err = esp_console_new_repl_uart(&hw_cfg, &repl_cfg, &repl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_console_new_repl_uart failed: %s", esp_err_to_name(err));
        return;
    }
    err = esp_console_start_repl(repl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_console_start_repl failed: %s", esp_err_to_name(err));
    }
}
