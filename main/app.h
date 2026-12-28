#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 打印板卡 / 驱动 / 引脚 / PSRAM 信息（串口 id 命令） */
void app_print_info(void);

/* 请求重新跑一遍 LCD 自检图样（串口 selftest 命令） */
void app_request_selftest(void);

/* 请求运行 M1 动态帧率测试（串口 fps [frames] 命令） */
void app_request_fps(int frames);

/* 打印 / 清空板端触摸原始记录（串口 tdump / tclear） */
void app_touch_dump(void);
void app_touch_clear(void);

/* M3.13 手势诊断（串口 gesture）：打印阈值/状态；sim 注入合成手势走同一状态机与动作分发 */
void app_gesture_info(void);
void app_gesture_sim(const char *what);

/* 启动串口命令行 REPL（UART0, 115200） */
void console_start_repl(void);

#ifdef __cplusplus
}
#endif
