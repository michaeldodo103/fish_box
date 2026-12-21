# 桌面鱼缸（LCD 模拟）实施规划 v0.5

> 基线：D:/esp_project/fish_box，两张实物照片（2026-12-20）  
> 状态：M0/M1 已验收；M2 水族箱场景（5 鱼/9 水草/14 气泡/沙床/昼夜）已实机运行，实测 33~35 fps（见 §12）  
> 本机环境：ESP-IDF v6.0.1（`D:\esp\v6.0.1\esp-idf`）、工具链 `C:\Espressif\tools`、VS Code 已装 `espressif.esp-idf-extension 2.3.0`

## 0. 拍板记录（2026-12-20）

| 项    | 决定                                                                            |
| ---- | ----------------------------------------------------------------------------- |
| 接线   | 共 10 根：触摸 4 根（SDA/SCL/3V3/GND）+ 显示 6 根（CS/SCK/D1/D0/D2/D3）；具体 GPIO 映射待补（见 §9） |
| 触摸   | 已接，纳入 MVP；触摸芯片型号未知，M0 用 I²C 扫描识别                                              |
| 外壳   | M4 阶段再做（M2 先裸机跑）                                                              |
| 功能范围 | 纯单机：不联网、无 NTP、无温湿度、无声；保留串口命令调参                                                |
| 开发环境 | ESP-IDF + VS Code（不用 Arduino）                                                 |

## 1. 结论先行

1. **硬件够用**：ESP32-S3（双核 240 MHz + 8 MB PSRAM）+ 1.5″ 360×360 RGB565 圆屏（QSPI），算力不是瓶颈，**瓶颈是 QSPI 带宽和驱动 IC 版本**。
2. **软件路线**：ESP-IDF v6.0.1 + VS Code；自写 QSPI 面板驱动（JD9855）或官方组件（若为 ST77916）；自研图层渲染，**不引入 LVGL**；纯单机，调参走串口 + 触摸 + BOOT 键。
3. **推进顺序**：M0 驱动点亮 + 触摸识别 → M1 渲染引擎测帧率 → M2 MVP 水族箱 → M3 触摸交互与昼夜 → M4 外壳桌搭 → M5 可选扩展。
4. **最大不确定项**：驱动 IC 可能是 JD9855 或 ST77916（初始化和驱动来源不同）；ESP-IDF 的 `esp_lcd` 只自带 st7789/ssd1306，**JD9855 需要自写 panel driver**，M0 先读 ID 分支。
5. **两个已排除的坑**：背光未引出（接电常亮，无软件调光）；触摸屏 INT/RST 只留了焊盘未接线，触摸只能轮询寄存器、复位需软复位（必要时补飞 1~2 根线）。

## 2. 硬件判定（来自照片 + 官方文档）

| 元件          | 型号                                       | 关键参数                                                                                                                                                                                         | 备注                                            |
| ----------- | ---------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------- |
| 主控板         | Waveshare ESP32-S3-DEV-KIT-NXRX，模块丝印“16” | **N16R8**：ESP32-S3-WROOM-1-N16R8，16 MB Quad Flash + 8 MB Octal PSRAM，双核 LX7 240 MHz，CH343 + CH334 单 Type-C                                                                                   | 来源：Waveshare 文档 ESP32-S3-DEV-KIT-NXRX 版本对比表   |
| 圆屏          | TK015F5785（底板丝印 TK015F5785_PB）           | 1.5″ 圆形 IPS，360×360，RGB565，QSPI，3.3 V，500 cd/m²，背光 4 颗白光 LED 并联，显示区 Φ38.16 mm、外形 44.32×44.32×3.5 mm                                                                                          | 驱动 IC：JD9855（部分同型号为 ST77916），以实测 ID 为准；BL 未引出 |
| 圆屏底板（已放大确认） | TK015F5785_PB                            | 两个 FPC 座（屏 + 触摸）；**左 GH 4 针丝印：SDA / SCL / 3V3 / GND**（触摸 I²C，并由此并供屏电源）；**右 GH 6 针丝印：CS / SCK / D1 / D0 / D2 / D3**（QSPI）；另有 `INT`、`RST` 焊盘（未接线）、`P / D(B)` 跳线焊盘、一颗丝印不可读的触摸芯片（QFN，位于左 FPC 左侧） | 4 + 6 = 10 根线，与实物一致                           |

### 2.1 引脚禁区（N16R8 上不能用/慎用）

| GPIO            | 原因                                            |
| --------------- | --------------------------------------------- |
| 26 ~ 32         | 内部 SPI Flash                                  |
| 33 ~ 37         | Octal PSRAM（排针上本身 NC，别接；GPIO35~37 被 PSRAM 占用） |
| 19 / 20         | 原生 USB D-/D+                                  |
| 43 / 44         | UART0（接板载 CH343 串口）                           |
| 0 / 3 / 45 / 46 | Strapping 引脚（上电电平影响启动/下载）                     |
| 48              | 板载 RGB LED（按 Waveshare 文档确认，可当状态灯）            |

### 2.2 接线映射（2026-12-20 已确认，与下表基线一致）

| 圆屏底板 | ESP32-S3 GPIO | 线色（参考） | 说明                     |
| ---- | ------------- | ------ | ---------------------- |
| SCK  | IO6           | —      | QSPI 时钟                |
| D0   | IO15          | —      | 数据 0                   |
| D1   | IO7           | —      | 数据 1                   |
| D2   | IO11          | —      | 数据 2                   |
| D3   | IO12          | —      | 数据 3                   |
| CS   | IO16          | —      | 片选，低有效                 |
| SDA  | IO4           | —      | 触摸 I²C SDA             |
| SCL  | IO5           | —      | 触摸 I²C SCL             |
| 3V3  | 3V3           | —      | **只接 3.3 V**，由该口并供屏与触摸 |
| GND  | GND           | —      | 共地；与 SCK 相邻更好          |

规则：线长 ≤ 15 cm；D0~D3 接反典型症状是**花屏/色乱**而非黑屏；QSPI 走线过长或供电弱是黑屏常见原因。

> 复核结论（2026-12-20）：用户确认 GND 线接的就是 **GND**（此前回报“GND/TXD”系书写误读），接线无误。

## 3. ESP-IDF 工程规划

### 3.0 工程结构

```
fish_box/
├── CMakeLists.txt
├── sdkconfig.defaults        # target esp32s3, 16MB flash, Octal PSRAM 80MHz, 240MHz
├── partitions.csv            # nvs + phy_init + factory(3MB) + assets(4MB, 精灵/背景资源)
├── main/
│   ├── main.c                # 启动流程：NVS → LCD → 触摸 → 场景 → 主循环
│   ├── bsp_pins.h            # 全部 GPIO 宏集中在这里（唯一改线的地方）
│   └── cmd_console.c         # 串口命令行（id/fps/feed/bright/dump 等）
└── components/
    ├── bsp_lcd/              # QSPI 总线 + 面板初始化(JD9855/ST77916 分支) + 分带推屏 API
    ├── bsp_touch/            # I²C 扫描 + 触摸驱动(按识别结果选 CST816 等) + 手势
    ├── tank_render/          # 帧缓冲、圆形裁剪、精灵 blit、DMA 分带、LUT
    ├── tank_scene/           # 背景/水草/鱼群状态机/粒子/昼夜调色
    └── tank_assets/          # 精灵与背景数据(嵌入 bin 或读 assets 分区)
```

### 3.1 驱动层选型（已核实本机 IDF 6.0.1 源码）

| 项                | 结论                                                                                                                                                                                       |
| ---------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `esp_lcd` 自带面板驱动 | 仅有 `st7789`、`ssd1306` → **不含 JD9855/ST77916**                                                                                                                                            |
| 若 ID = ST77916   | 用组件管理器 `espressif/esp_lcd_st77916`（v2.0.2，支持 SPI & QSPI），init 命令可自定义传入                                                                                                                   |
| 若 ID = JD9855    | 自写 `bsp_lcd`：基于 `esp_lcd_new_panel_io_spi`（`quad_mode=true`、`spi_mode=3`、`lcd_cmd_bits=32`、`lcd_param_bits=8`）+ 厂商 init 序列；命令 `(cmd<<8)\|(0x02<<24)`、像素 `(cmd<<8)\|(0x32<<24)`、RGB565 小端 |
| IC ID 读取         | 命令 `0x04` 读 4 字节：JD9855 = `FF 98 55 00`；其它值按 ST77916 处理并记录                                                                                                                               |
| 总线参数             | SPI2_HOST，`max_transfer_sz = 360*360*2`，`pclk_hz` 20 MHz 起测（再试 30 / 40 MHz），`trans_queue_depth = 10`                                                                                     |
| 背光               | 底板未引出 BL → 常亮，无软件调光（亮度只能靠画面内容或后期加 MOS 管/换模组）                                                                                                                                             |
| 触摸               | 先 I²C 扫描（100 kHz，7 位地址）：`0x15` = CST816 系列、`0x38` = FT6x36 系列、`0x1A/0x5A` 等；命中 CST816 则用 `espressif/esp_lcd_touch_cst816s`，INT 未接时改为轮询读坐标寄存器；RST 未接时用软复位/上电复位                            |

### 3.2 渲染层要点

- 帧缓冲：`360×360×2 = 259,200 B ≈ 253 KiB`，放 PSRAM（`heap_caps_malloc(..., MALLOC_CAP_SPIRAM)`），推屏时按带拷入内部 RAM 的双 DMA 缓冲（每带 40 行 = 28.8 KB）。
- 带宽账（决定帧率上限）：

| QSPI 时钟 | 理论带宽（4 线） | 整帧耗时    | 整帧理论上限   | 30 fps 结论   |
| ------- | --------- | ------- | -------- | ----------- |
| 20 MHz  | 10 MB/s   | ≈ 26 ms | ≈ 38 fps | 必须分带/脏区     |
| 30 MHz  | 15 MB/s   | ≈ 17 ms | ≈ 58 fps | 可整帧，建议只刷变化带 |
| 40 MHz  | 20 MB/s   | ≈ 13 ms | ≈ 77 fps | 有余量（需实测稳定）  |

- 降带宽三招：① 静态背景只整刷一次，之后只刷变化带；② 精灵只画不透明像素（colorkey/1-bit mask，不做逐像素 alpha 混合）；③ 数学全部查表 + 整数定点，内层不做 `sinf/atan2f/sqrtf`。
- 推屏用 `esp_lcd_panel_io_tx_color` 异步 + 回调信号量，双缓冲流水线；任务划分：core 0 渲染+推送，core 1 触摸/串口/场景逻辑（无需 WiFi 任务）。
- 资源管线：PC 端 Python（PIL/numpy）导出 RGB565 + mask 的精灵与背景（bin），写入 `assets` 分区或编译期嵌入；启动时加载到 PSRAM。
- 目标：**动态场景稳定 30 fps**；M1 用动态测试图实测并记录 pclk 上限，不达标先调 pclk/减粒子，不上 LVGL。

### 3.3 场景层设计（MVP，纯单机）

| 层     | 内容                                                      | 实现要点                                     |
| ----- | ------------------------------------------------------- | ---------------------------------------- |
| 背景    | 深浅蓝渐变 + 顶部水面亮带 + 底部沙床/石头                                | 启动时程序化生成一次存 PSRAM，之后基本不动                 |
| 光柱/焦散 | 2~3 条斜向亮带缓慢摆动                                           | 低帧率叠加，只影响背景区域                            |
| 水草    | 3~5 丛正弦摆动                                               | 按列偏移横向剪切，不逐像素算                           |
| 鱼群    | 5~12 条，多鱼种                                              | 状态机：游荡 → 转向 → 趋食 → 受惊；圆边界回正；按 y 做深度缩放与压暗 |
| 气泡    | 沙床/水草处生成上升                                              | 小精灵 + 正弦横摆，到水面消失                         |
| 食物    | 触摸点按撒落，鱼趋近吃掉                                            | 粒子数组，上限 20                               |
| 昼夜    | 无 NTP → 用**虚拟时钟**：默认 1 天 = 10 分钟（`Kconfig` 可调），按相位做通道调色 | 每 10 s 更新一次调色表；上电从白天开始                   |

### 3.4 交互与调参（无网络）

- 触摸：点按 = 撒食物；滑动 = 惊鱼；长按 2 s = 暂停/继续游动（或切昼夜）。
- BOOT 键：短按喂食（触摸未调通时的兜底）。
- 串口命令（115200，CH343 口）：`id`、`fps`、`feed`、`speed`、`day [0-24]`、`scan`（I²C 扫描）、`selftest`（纯色/彩条/渐变动画）。
- 配置存 NVS（鱼数、虚拟一天时长、亮度系数等），掉电不丢。

## 4. 里程碑与验收门

| 阶段        | 做什么                                                                        | 验收门                                      | 预计有效工时 |
| --------- | -------------------------------------------------------------------------- | ---------------------------------------- | ------ |
| M0a 点亮    | 建 IDF 工程（target esp32s3、16MB Flash、Octal PSRAM）；`bsp_lcd` 读 IC ID；纯色/渐变/彩条 | 串口打印 ID 与初始化分支；全屏纯色无花屏；连跑 10 分钟正常        | 0.5 天  |
| M0b 触摸识别  | `bsp_pins.h` 定稿；I²C 扫描并读出触摸地址/芯片；点按能出坐标                                    | 串口打印 5 次以上稳定点击坐标                         | 0.5 天  |
| M1 渲染引擎   | PSRAM 帧缓冲、双 DMA 缓冲分带推送、圆形裁剪、精灵 blit、测帧率                                    | 360×360 动态测试图 ≥ 25 fps（目标 30），记录 pclk 上限 | 1~2 天  |
| M2 MVP 鱼缸 | 背景、光柱、水草、气泡、5 条鱼、虚拟昼夜调色                                                    | 连跑 1 小时稳定；30 fps；主观“像水在动”                | 3~5 天  |
| M3 交互打磨   | 触摸喂食/惊鱼/长按、BOOT 键、串口命令行、NVS、触摸与鱼的趋食反应                                      | 撒食后 3 s 内鱼群靠近；断电重启设置保留                   | 2~4 天  |
| M4 外壳桌搭   | 3D 打印或亚克力外壳（形态届时定）、固定板与屏、理线、单 Type-C 供电                                    | 单线供电 5 s 内自动进鱼缸；正面无飞线                    | 2~4 天  |
| M5 可选扩展   | 光感/温湿度、DS3231 真实时钟、水声白噪、OTA                                                | 按需立项                                     | —      |

## 5. 外壳与桌搭形态（M4 再拍板）

| 方案          | 做法                               | 优点            | 缺点       |
| ----------- | -------------------------------- | ------------- | -------- |
| A 圆形舷窗鱼缸    | 3D 打印圆筒/胶囊底座，圆屏作正面观察窗，屏前加透明亚克力圆片 | 最贴合圆屏，成本低，体积小 | 造型偏“电子钟” |
| B 方形亚克力观察窗  | 打印方缸外壳，圆屏嵌入正面开圆孔                 | 一眼认出是鱼缸，桌搭感强  | 体积大，打印件多 |
| C 圆屏 + 氛围底座 | 圆屏嵌在倾斜底座上，底座藏板与线                 | 制作最快，方便调角度    | “模拟”感弱一点 |

注意：屏背光常亮无法软件调光 + 圆形板背面已有螺丝孔 → 外壳需为屏的 3 个安装孔留柱位，并把 Type-C 口朝后或朝侧。

## 6. 物料清单

| 类别     | 项                                           | 备注        |
| ------ | ------------------------------------------- | --------- |
| 已有     | ESP32-S3-DEV-KIT-NXRX、TK015F5785 圆屏（含 GH 线） | 已连接       |
| 必购     | USB-C 数据线（细、弯头）、5 V/1 A 电源头                 | 桌搭理线      |
| 必购     | 洞洞板/2.54 排母排针、硅胶线                           | 终版告别杜邦线   |
| 必购     | 外壳：3D 打印件或亚克力圆片 + 底座                        | 约 20~60 元 |
| 可选（M5） | AHT20、BH1750、DS3231、M2 螺丝/热熔胶               | 各约 8~15 元 |

## 7. 风险与对策

| 风险                         | 症状                 | 对策                                                                          |
| -------------------------- | ------------------ | --------------------------------------------------------------------------- |
| 驱动 IC 不是 JD9855（是 ST77916） | 按 JD9855 初始化后黑屏/白屏 | M0 先读 ID；`bsp_lcd` 内分两套实现，按 ID 走分支                                          |
| D0~D3 线序错                  | 花屏、颜色错乱            | 按 §2.2 逐根核对（底板丝印 D0/D1/D2/D3 已确认）                                           |
| 触摸芯片未知 / INT、RST 未接        | I²C 无应答、读不到坐标      | ① 先扫描地址，按地址试 CST816/FT 驱动；② 不依赖 INT，轮询寄存器；③ 仍不行补飞 RST/INT 到空闲 IO（如 IO1/IO2） |
| 帧率不够                       | 卡顿、撕裂              | 分带/脏区推送；pclk 提至 30~40 MHz 实测；减粒子与半透明；背景常驻                                   |
| PSRAM 分配失败                 | 启动崩溃/返回 NULL       | sdkconfig 选 Octal PSRAM 80 MHz；分配后判空并打日志                                    |
| IDF 6.0 API 变更             | 编译报错               | 以本机 v6.0.1 `esp_lcd` 头文件为准，先用官方 `examples/peripherals/lcd` 的 spi_lcd 例子做骨架  |
| 供电/信号不稳                    | 偶发黑屏、重启            | 线短、共地加粗；终版焊洞洞板；测 3V3 与背光电流                                                  |
| 引脚冲突                       | 启动异常、串口无输出         | 避开 §2.1 禁区；3V3/GND 只从底板 3V3/GND 取                                           |

## 8. M0 交付物（待接线确认后开始）

1. `sdkconfig.defaults`、`partitions.csv`、工程骨架（可 `idf.py build`）。
2. `main/bsp_pins.h`：按实际接线填 8 个 GPIO 宏。
3. `components/bsp_lcd`：ID 读取 + JD9855 / ST77916 初始化分支 + `push_band()` + `selftest` 彩条。
4. `components/bsp_touch`：I²C 扫描 + 触摸坐标读取（`scan` / `touch` 命令）。
5. 验收：`id` 打印正确 IC ID；`selftest` 画面无花屏；`scan` 找到触摸地址并打印点击坐标。

## 9. 接线映射（已解除）

2026-12-20 确认：SCK=IO6、D0=IO15、D1=IO7、D2=IO11、D3=IO12、CS=IO16、SDA=IO4、SCL=IO5、3V3=3V3、GND=GND（10 线），已写入 `components/bsp_pins/include/bsp_pins.h`。

## 10. M0 实施记录（2026-12-20）

### 10.1 已落盘文件

| 路径                                                     | 内容                                                                                                                       |
| ------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------ |
| `CMakeLists.txt`、`sdkconfig.defaults`、`partitions.csv` | 工程根：esp32s3、16MB Flash @80MHz、Octal PSRAM @80MHz、240MHz、nvs/phy_init/factory 3M/assets 4M                                |
| `components/bsp_pins/include/bsp_pins.h`               | 全部引脚宏（10 线 + BOOT + RGB LED）                                                                                             |
| `components/bsp_lcd/`                                  | QSPI 总线（SPI2_HOST, quad_mode, mode3, 20MHz）+ JD9855 厂商初始化序列 + 分带推屏 `bsp_lcd_draw_bitmap` + `bsp_lcd_fill_rect`           |
| `components/bsp_touch/`                                | I2C 主总线（SDA=IO4/SCL=IO5，内部上拉）+ 候选地址探测（0x15/0x38/0x1A/0x5A/0x14/0x5D/0x2E）+ 全总线扫描 + 寄存器 0x01..0x06 轮询（CST816/FT6x36 兼容布局） |
| `main/main.c` `app.h`                                  | 上电流程、tank 任务（20ms 轮询触摸 + 图样调度）、10 段自检图样（纯色 5 段 / 灰阶渐变 / RGB 三通道渐变 / 彩条 / 圆形十字 / 径向亮度）+ 空闲蓝色渐变                            |
| `main/cmd_console.c`                                   | UART0 115200 命令行：`id`、`selftest`、`scan`、`touch`、`help`                                                                   |

### 10.2 与计划的两处偏差（已确认可接受）

1. **不读 IC ID**：JD9855 的 RDDIDIF(0x04) 在 QSPI 4 线模式下需特定 quad read 帧（手册 Fig 7.11，esp_lcd 的 rx_param 不支持 quad 读），且同型号 TK015F5785 已被厂商驱动与第三方实测确认为 JD9855，因此 M0 直接按 JD9855 初始化；若实机黑屏，再切换 ST77916 分支（组件 `espressif/esp_lcd_st77916`）。
2. **无 BL 调光**：硬件未引出，常亮。

### 10.3 编译验证

- 环境：ESP-IDF v6.0.1（`D:\esp\v6.0.1\esp-idf`）+ `C:\Espressif\tools`，激活脚本 `C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1`。
- `idf.py set-target esp32s3` + `idf.py build` 成功，0 warning；`fish_box.bin = 0x463e0`（约 287 KB，占 3MB 分区 9%）。
- 实机未验：本机当前无 CH343 串口（只有蓝牙 COM 口），需插板后执行 `idf.py -p COMx flash monitor`。

### 10.4 实机验收清单（烧录后逐条勾）

| # | 操作             | 预期                                                                                 |
| - | -------------- | ---------------------------------------------------------------------------------- |
| 1 | 上电看串口日志        | `fish_box M0 boot` → `LCD ready: JD9855 QSPI ...` → `touch ready at 0x15`（或其他候选地址） |
| 2 | 观察屏幕           | 自动依次：红/绿/蓝/白/黑圆 → 灰阶渐变 → R/G/B 三段 → 8 色彩条 → 白底红十字 → 径向亮度 → 蓝色静止渐变；圆外全黑，无花屏/撕裂      |
| 3 | 输入 `id`        | 打印芯片、Flash/PSRAM 大小（PSRAM 应约 8 MB）、引脚、触摸地址                                         |
| 4 | 输入 `selftest`  | 重跑一轮图样                                                                             |
| 5 | 输入 `scan`      | 至少列出触摸地址 0x15（或 0x38 等）                                                            |
| 6 | 输入 `touch` 并点屏 | 3 s 内打印 `touch x=.. y=.. gesture=..`，同时日志出现 `TOUCH press / move / release`         |
| 7 | 连续运行 10 分钟     | 无花屏、无重启、日志无 `timeout`/`failed`                                                     |

## 11. M1 实施与验收记录（2026-12-20）


### 11.1 新增组件 `components/tank_render`

| 项       | 实现                                                                                         |
| ------- | ------------------------------------------------------------------------------------------ |
| 帧缓冲     | PSRAM 360×360 RGB565 = 259,200 B（`heap_caps_malloc(MALLOC_CAP_SPIRAM)`），剩 7930 KB 可用       |
| 绘制 API  | `tr_fill` / `tr_fill_rect` / `tr_blit`（color-key 透明精灵），全部自动标脏                              |
| 推屏      | `tr_flush()`：只推脏区，按 40 行一带对齐切带，`bsp_lcd_draw_bitmap` 分带 DMA；圆外像素在 flush 时强制写 0（圆形裁剪在渲染层兜底） |
| 验收 demo | `tr_fps_demo()`：静态竖向蓝渐变 + 8 个 12×12 运动精灵（碰边反弹），逐帧擦除/重绘，统计 avg/min/max 与整帧全推耗时              |
| 串口命令    | `fps [frames]`（默认 240，范围 10~2000），在渲染任务里阻塞执行后打印结果并恢复 idle 画面                               |

### 11.2 实测结果（COM10）

```
12px 精灵 240 帧: fps: frames=240 avg=19.41ms (51.5 fps) min=9.00 max=33.00 full_flush=38.51ms balls=8
24px 精灵 360 帧: demo: frames=360 avg=23.76ms (42.1 fps) min=11.00 max=35.00 full_flush=38.58ms balls=8
```

- 动态帧率 **51.5 fps（12px 精灵）/ 42.1 fps（24px 精灵）**，远高于 M1 验收门 25 fps / 目标 30 fps（20 MHz QSPI 下）。
- 为便于目视确认：上电自检后自动播 360 帧（约 8.6 秒）24px 精灵演示；串口 `demo [secs]` 可随时重播（默认 20 秒）。
- 整屏全推 38.51 ms（≈26 fps 上限，含 9 带逐带字节交换 + SPI 26 ms）；日常只推脏带，8 精灵场景 avg 19.4 ms。
- 结论：M1 通过，暂不需要把 pclk 提到 40 MHz。
- 启动日志：`tank_render: framebuffer ready: 360x360 RGB565 in PSRAM (259200 B), band=40 rows`；`id` 多一行 `render : ready=1`。

### 11.3 触摸（M0b）结论：X 轴间歇性异常，疑硬件                                                                                                                                                                                                                                                                                                                                                                                                        

| 轮次                   | X 轴表现                                    | Y 轴                                          |
| -------------------- | ---------------------------------------- | -------------------------------------------- |
| 复插 FPC 后第 1 轮（253 条） | 首个按压 X=1 冻结 1.3 s，随后横向滑动恢复，全程平滑 1→242 变化 | 正常（74~298）                                   |
| 五点定标（22 条）           | 全部 X=1                                   | 中心 y=161~167 / 下部 y=293（边缘触摸区有无效圈，上/左/右缘未触发） |
| 机械验证（242 条）          | 按屏/按 FPC 座过程全程 X=1（仅 1 次到 4）             | 中心 y=180 精确、边缘 138~328                       |

- 已排除：I²C 读错位（单字节与批量读逐位一致）、芯片未初始化（ID 0xB7 稳定）、驱动解析（Y 精确 180 证明字节序/位移位正确）、自动休眠（已写 `0xFE=0xFF` 禁用）。
- 判定：触摸玻璃 X 电极 → 软排线 → FPC 座的模拟通道接触/压合不稳或面板缺陷，受压/形变时偶尔恢复。软件无法修。
- 处置：① 让用户重新插拔并清洁触摸 FPC 金手指再看一次；② 仍不行找卖家换屏（附喷码与定标日志作证据）；③ 交互兜底用板上 BOOT(GPIO0) 按键，触摸驱动保留、可用时自动启用。


## 12. M2 实施与验收记录（2026-12-20）

### 12.1 新增组件 `components/tank_scene`

| 项 | 实现 |
|---|---|
| 静态层 | PSRAM 缓存 `s_bg`（259 KB）：竖向水体渐变（顶部水面反光带）+ 2 块远景暗丘剪影 + 波浪沙床（hash 颗粒三色） |
| 动态层 | 9 根水草（正弦摆动茎 + 交替叶片）、14 个气泡（上浮 + x 摆动 + 空心环）、5 条鱼（程序生成精灵：椭圆身 + 叉尾 + 眼睛，左右镜像，尾摆按列正弦偏移） |
| 昼夜 | 虚拟时钟（默认 1 天 = 600 s），亮度 0.32(夜)~1.0(午) 量化成 32 档，仅在跨档时重建静态层并全屏刷新（约 10 s 一次） |
| 增量策略 | 每帧只做两件事：① 用上一帧记录的元素矩形从 `s_bg` 拷回擦除；② 重画动态元素并 `tr_mark_dirty`，随后 `tr_flush()` 只推脏区 |
| 新 API（tank_render） | `tr_framebuffer()` / `tr_mark_dirty()`，场景层直写帧缓冲 |
| 串口命令 | `scene`（fps/tod/level/鱼数）、`tod [0..1]`（0=午夜 0.5=正午）、`day [秒]`（10..86400） |

主程序改动：上电**直接进入水族箱**（去掉上电自动自检与自动小球演示，`selftest` 改为按需命令）；`demo`/`fps`/`selftest` 结束自动回水族箱并全屏重绘；触摸轮询 20ms→40ms 一次。

### 12.2 实测（COM10，20 MHz QSPI）

```
scene ready: 5 fish, 14 bubbles, 9 weeds, day=600s tod=0.42
scene: fps=35.1 tod=0.425 level=30/31 day=600s fish=5 bubbles=14 weeds=9
scene: fps=32.9 tod=0.427 level=30/31 day=600s fish=5 bubbles=14 weeds=9
tod 0.0  -> level=10/31（夜间，亮度 0.32）
scene: fps=33.1 tod=0.007 level=10/31
```

- 稳定 **33~35 fps**（目标 30 fps），全程 0 warning / 0 timeout / 0 overflow。
- 20 MHz 下整屏全推 38.5 ms（≈26 fps 上限），因此帧率由脏区覆盖率决定；如需更大余量，可把 `bsp_lcd.c` 的 `pclk_hz` 提到 40 MHz（实测后再定，当前未改，优先保稳定）。
- 生成 PNG 预览核对观感（Python 同公式复算一帧）：水体渐变、沙床、暗丘、水草、气泡、5 条鱼形态正常。

### 12.3 待目视验收项

| # | 观察点 | 预期 |
|---|---|---|
| 1 | 上电 | 直接是水族箱：蓝色渐变水体 + 沙床 + 9 根摆动水草 + 气泡上浮 + 5 条彩色鱼游动 |
| 2 | 鱼 | 5 条颜色各异（橙大/黄小/蓝/粉/青绿小），会转向、上下浮动、尾摆 |
| 3 | 圆外 | 纯黑，无内容溢出 |
| 4 | 串口 `tod 0` | 切到夜晚（整体明显变暗，鱼仍可辨）；`tod 0.42` 回到白天 |
| 5 | 连续运行 1 小时 | 不花屏、不重启、帧率不崩 |

## 13. 帧率修复与 P1 主题（2026-12-20）

### 13.1 帧率 22 → 54~59 的三处根因与修复

| # | 根因 | 证据 | 修复 |
|---|---|---|---|
| 1 | 鱼尾摆每像素调用 `sinf`，相位随运行时间增大后 newlib 进慢速大参数归约（慢 ~8 倍） | `fish` 阶段 2.0ms → 运行 17s 后涨到 17.3ms（越跑越慢） | 角度先折回 [-π,π]（`ts_wsinf`）；尾摆正弦按列预算一次，内层不调 sinf → 0.8ms |
| 2 | 脏区取所有矩形外包大框，对象散开后几乎每帧整屏推 259KB | 帧率 35→22 与对象扩散同步 | `tr_flush` 按 40 行带分组 + 横向合并，只推真实变动区域；`restore_rect` 擦除区也标脏 |
| 3 | `esp_lcd` 中断+信号量路径单次传输 4~5ms 调度延迟 | 推 1608px/4 次仍等 18.8ms；ISR 6ms + 唤醒 5~13ms | `bsp_lcd` 改用 SPI master **轮询直发**（自管设备句柄、照抄线上字节序协议），按 40 行分块保证 DMA 缓冲留在内部 RAM |

- `scene` 新增 `perf`（step/flush/推送像素/calls）、`phase`（restore/weeds/bubbles/fish/bg）、`lcd`（win/swap/tx）分段耗时，后续调优直接看。
- 修复后热带主题实测 **54~59 fps**（此前 M2 为 33~35 fps）。

### 13.2 P1-1 素材管线

| 项 | 实现 |
|---|---|
| 分区 | `partitions.csv` 沿用 `assets, data, 0x40, 0x310000, 4M`（自定义 subtype 0x40，label `assets`） |
| 资源包格式 | AQAS v1：16B 头（`AQAS` 魔数/版本/条目数/总长）+ N×40B 索引（name[22]/offset/len/w/h/fmt/crc32）+ RGB565 小端负载 |
| 打包 | `tools/asset_pack.py`：ffmpeg/ffprobe 解码 `assets_src/*.png` → RGB565（4×4 Bayer 抖动防渐变色带）→ `build/assets.bin`，校验尺寸/名/总大小（4MB 上限） |
| 烧录 | 根 CMake 注册 `esptool_py_flash_target_image(flash assets 0x310000 ...)` 并让 `flash` 依赖 `assets_pack`，`idf.py flash` 自动一并烧素材 |
| 运行时 | 新增组件 `components/tank_assets`：`ta_init/ta_find/ta_info_at/ta_map`；`esp_partition_mmap` 零拷贝映射，失败回退 PSRAM 整图读入 |

### 13.3 P1-2/3 主题框架与中式主题

- `tank_scene.c` 收敛为引擎（昼夜/脏区/静态层缓存/推屏/切换/轮换）；主题按文件拆：`tank_theme.h`、`theme_tropical.c`（原 M2 场景原样迁移为 theme 0）、`theme_chinese.c`、`fish.c`（纺锤形 + 锦鲤长身大尾，红白/丹顶/黄金/墨鲤四种花纹）、`tank_scene_internal.h`（共享小工具）。
- 主题表 `theme_desc_t`：id/中文名/背景素材名/`build_bg(lvl)`/`init`/`draw_plants(b256)`/`bubble_floor`/鱼种表/气泡数/植物数/鱼巡游安全区（水墨底图把鱼限制在水域内，避免游到远山）。
- 中式主题：素材 `zh_bg` 360×360（由 `art_src/zh_bg_a.png` 缩放、抖动转 RGB565；候选 B 留在 `art_src/zh_bg_b.png`）；底图按 32 档亮度调暗；程序化叠加 2 根竹 + 3 片荷叶 + 6 气泡 + 4 条锦鲤；夜晚（b256<200）在亭子灯笼 (281,168) 与水面倒影 (281,224) 叠加暖光；素材缺失时自动降级为程序化水墨（青绿宣纸底 + 远山 + 月 + 墨岸）。
- 夜间仍沿用虚拟时钟 32 档压暗；`tod`/`day` 行为不变。

### 13.4 P1-4 命令、轮换与实测

- 新增 API：`ts_theme_count/id/name/bg/find`、`ts_set_theme`、`ts_set_theme_by_id`、`ts_theme_next`、`ts_set_rotation`；`ts_stats_t` 增 `theme_idx/theme[12]/rotate_sec/rotate_enabled`。
- 串口命令：`theme`（列表）、`theme <序号|id|next>`、`rotate [秒|off]`（默认 600s，范围 5~86400）；`scene` 末尾增 `theme=<idx>:<id> rotate=<s>/<on|off>`；`id` 增 theme/assets 行。
- 实机实测（COM10）：

```
boot: tank_assets: assets ready: 1 asset(s) in partition 'assets' (4096 KB) / zh_bg 360x360 fmt=0 259200 B
tropical : fps 54~59（回归，与修复后一致）
theme 1  : theme [1] chinese (中式): 4 fish, 6 bubbles, 5 plants, bg=zh_bg；asset 'zh_bg' mapped
chinese  : fps 62~76（白天 level 30~31），夜景 level 10/31 fps 66.8
rotate 5 : 6.5s 后自动 chinese→tropical 生效；theme next 生效；连续切换 10 次 PSRAM free 7657 KB 不变（无泄漏）
```

- 用户目视待确认项：中式主题整体观感（亭/竹/荷/锦鲤/夜灯）、候选底图 A/B 取舍。

### 13.5 下一步（P1 验收后）

- P2：加勒比（白沙滩/珊瑚/小丑鱼蓝吊）+ 日式（枯山水/石灯笼/樱枝锦鲤）；P3：北冰洋（浮冰/极光/鳕鱼水母）。
- 遗留：触摸换屏（X 轴硬件缺陷）、M3 交互（BOOT 键、NVS、喂食）、可选 pclk 40MHz。

## 14. P2 + P3：加勒比 / 日式 / 北冰洋主题（2026-12-21）

### 14.1 素材（4 张底图并存，分区占用 1,036,976 B / 4 MB = 24.7%）

| 主题（序号 / id） | 素材名 | 选定底图（候选留档在 `art_src/`） | 说明 |
|---|---|---|---|
| 加勒比（2 / `caribbean`） | `cb_bg` | `art_src/cb_bg_b.png`（A/B 候选：cb_bg_a / cb_bg_b） | 绿松石→宝蓝海水、水面光束、两侧珊瑚礁（脑/管/扇）+ 白沙滩 + 海星 |
| 日式（3 / `japanese`） | `jp_bg` | `art_src/jp_bg_b.png`（jp_bg_a / jp_bg_b） | 苔绿樱枝 + 枯山水沙纹 + 左侧苔石 + 右侧石灯笼 + 竹篱 |
| 北冰洋（4 / `arctic`） | `ar_bg` | `art_src/ar_bg_b.png`（ar_bg_a / ar_bg_b） | 冰架/冰柱 + 极光冷绿 + 雪白石床 + 两侧冰雪岩 |

### 14.2 代码改动

- `tank_theme.h`：新增形状 `OVAL`（圆身礁鱼扇尾）、`SLIM`（细长小鱼）、`JELLY`（水母伞盖+触须）；新增花纹 `CLOWN / BLUETANG / SNAPPER / MEDAKA / SPECKLE / CHAR / JELLY`；新增编译期宏 `TS_RGB(r,g,b)`。
- `fish.c`：新增 `make_oval_sprite`（小丑鱼三条白环带黑边 / 蓝吊宝蓝身+深色斑块+黄尾 / 黄尾笛鲷银身黄侧线黄尾）、`make_slim_sprite`（青鳉青背银腹 / 鳕鱼褐身斑点浅侧线 / 红点鲑橄榄背红点橙鳍）、`make_jelly_sprite`（半透明伞盖 + 淡粉伞缘 + 5 条弯曲触须）；尾摆幅度/频率按形状分档（水母靠列偏移产生脉动感）。
- `tank_scene.c` 导出主题共用工具：`ts_lvl_to_b256`、`ts_bg_load_asset`（素材按 32 档调光）、`ts_bg_add_glow`（RGB 三通道可调的柔光叠加）；`k_themes` 注册 5 主题。
- `theme_caribbean.c`：3 簇宽叶海草（4 叶/簇，随水摆动）、10 气泡、2 小丑鱼 + 2 蓝吊 + 2 黄尾笛鲷；鱼区 x 96..262 / y 80..235；夜（b256<195）水面冷蓝柔光。
- `theme_japanese.c`：左侧竹 2 根（基点 y=326）、12 片飘落樱花瓣（按 `ts_t` 确定轨迹，圆形裁剪）、4 气泡、红白+黄金锦鲤 2 条（慢速）+ 青鳉 4 条；鱼区 x 102..258 / y 150..282；夜（b256<200）石灯笼 (314,207) 暖光 + 地面淡反光。
- `theme_arctic.c`：冰藻 3 缕、6 气泡、鳕鱼 2 + 北极红点鲑 2 + 水母 2；鱼区 x 104..236 / y 112..266；夜（b256<195）上部极光冷绿柔光 2 处。
- `components/tank_scene/CMakeLists.txt` 增加三个主题源文件。命令/轮换无需新改（`theme`/`rotate` 自动覆盖 5 主题）。

### 14.3 实机实测（COM10，20 MHz QSPI）

```
启动: assets ready: 4 asset(s)  (ar_bg / cb_bg / jp_bg / zh_bg 各 360x360 259200 B)
热带  : 55~56 fps    中式 : 62~76 fps    加勒比 : 86~106 fps（夜 89~94）
日式  : 105~129 fps（夜 125）            北冰洋 : 126~153 fps（夜 131）
rotate 5: 5s 后自动切到下一主题生效；theme next 正常；连续切换 12 次 PSRAM free 7659→7656 KB（±3 KB 波动，无泄漏）
0 warning / 0 error / 0 LCD timeout
```
- 离线近似预览：`art_src/p2_caribbean_day.png`、`p2_japanese_day.png`、`p2_arctic_day.png` 及对应 `*_night.png`（由 `art_src/preview_p2.py` 按固件同公式渲染）。
- 五个主题全部落地；剩余事项：触摸换屏、M3 交互（BOOT 键、NVS 记忆主题、喂食）、可选 pclk 40 MHz。

## 15. M3 交互打磨（2026-12-21）

### 15.1 新增与改动

- 新增组件 `components/bsp_button`：BOOT 键（GPIO0，内部上拉、低有效），25 ms 消抖；短按（<1.2 s 释放）→ 撒食，长按（满 1.2 s 即触发一次）→ 下一主题；`bsp_button_level` / `bsp_button_counters` 供 `key` 命令诊断。
- `tank_scene`：
  - 食物系统：`MAX_FOOD=12`，`ts_feed(x,y,n)` / `ts_feed_auto(n)`；3×3 暖色颗粒，初始下沉 11~20 px/s、左右轻摆，≥0.45 s 可被吃，落到 `min(bubble_floor, fish_ymax)-1` 后停住，30 s 未被吃自动消失；坐标自动夹进当前主题鱼巡游区。
  - 趋食：`ts_food_seek` 找 240 px 内最近颗粒；非水母鱼目标锁定该颗粒、加速 2.2×，9 px 内 `ts_food_eat` 吞下，`eat_cd=0.6 s` 逐颗吃；吃后继续锁定下一颗。
  - 惊鱼：`ts_scare(x,y)` 记录惊慌源，`ts_scare_get` 2.4 s 内驱动鱼朝反方向目标加速 2.7× 散开。
  - 暂停：`ts_set_paused` 令 `sim_dt=0`，冻结 `ts_t`、昼夜、气泡、食物、鱼与植物摆动；仍照常渲染/推屏；主题轮换按现实时间不受暂停影响。
  - NVS：命名空间 `fishbox`，键 `theme`(i32) / `tod`(i32×1e5) / `day`(i32) / `rot`(i32) / `rot_en`(u8)；改主题（含自动轮换）、`tod`、`day`、`rotate` 即保存；`ts_init` 先读 NVS 再应用主题；`ts_cfg_reset` 擦除并恢复默认（主题 0 / tod 0.42 / day 600 / rotate 600 on）。
  - 切换主题清空残留食物与惊鱼状态（暂停保持）。
- `fish.h`：`fish_t` 增加 `eat_cd`。
- `main.c`：
  - 触摸手势：记录按压起点/时长/累计位移；释放时 ≥26 px 为滑动→惊鱼，≥2 s 为长按→暂停切换，否则点按→撒 3 颗；X≤2（触摸 X 硬件卡 1）时用 x=180 兜底，Y 保留。
  - 主循环每帧轮询 BOOT 键并执行短按/长按动作；`app_print_info` 增加 input 行与 food/eaten/paused。
  - `bsp_button_init` 于 `app_main` 调用。
- `cmd_console.c`：新增 `feed` / `scare` / `pause` / `cfg [reset]` / `key`；`scene` 增加 `food/eaten/paused`。

### 15.2 实机实测（COM10，20 MHz QSPI）

```
启动: bsp_button: BOOT button ready on IO0 (active low); nvs cfg: none (defaults) -> theme 0 热带
key : boot: ready=1 level=1 (0=pressed) short=0 long=0
feed: spawned 4, active=4, eaten=0 -> +0.42s 剩 1 颗/已吃 3，+1.26s 全吃完（4/4）
feed 130 210 6 -> ~1.6s 内吃完；feed 1 10 8 -> 夹进鱼区生成 8；再 feed 350 350 8 -> 生成 4 达到上限 12
pause on -> feed 4 后 1.8s 内 food=4、tod 不变（冻结）；pause off -> 1.26s 内吃完
scare 180 170 -> 正常打印，无报错
NVS: 设 theme 3 / tod 0.1 / day 900 / rotate 300 后复位重启 -> "nvs cfg: 5 key(s) loaded (theme=3 tod=0.101 day=900s rotate=300s/on)"，theme [3] japanese 生效
cfg reset -> 复位重启 -> "nvs cfg: 5 key(s) loaded (theme=0 tod=0.420 day=600s rotate=600s/on)"，热带恢复
五主题 fps: 热带 55 / 中式 70 / 加勒比 97 / 日式 113 / 北冰洋 112；0 warning / 0 error / 0 timeout
```

### 15.3 验收对照

| M3 验收门 | 结果 |
|---|---|
| 撒食后 3 s 内鱼群靠近、吃掉食物 | 通过：实测 1~2 s 内 4~6 颗被吃（趋食锁定 + 吞食计数） |
| 触摸点按/滑动/长按 | 逻辑已实现并实机编译运行；本机触摸 X 轴硬件缺陷仍在（X 卡 1，Y 精确），点按/惊鱼已用 x=180 兜底；需用户实机触按复核，彻底解决需换屏 |
| BOOT 键短按喂食 / 长按切主题 | 驱动初始化与电平正常（level=1）；需用户实物按键复核事件 |
| 设置掉电保留 | 通过：5 项写入 NVS，复位后逐项恢复；`cfg reset` 回默认并再次掉电保留 |
| 串口命令行 | 通过：`feed / scare / pause / cfg / key` 全部可用；`scene` 含食物/已吃/暂停 |

### 15.4 待办

- M4 外壳桌搭：需先拍板形态（圆形舷窗 / 方形亚克力 / 圆屏+底座）再开工。
- 触摸换屏（可选）；BOOT 键与触摸手势需实物复核。

## 16. 鱼的游动自然度打磨（M3.5，2026-12-21）

用户反馈"鱼很不自然，很像一张纸一样在游荡"。根因：旧实现是刚性精灵平移 + 全列同幅竖向摆动（连头部一起晃）+ 无俯仰 + vx 过零瞬间镜像翻面 + 匀速。

### 16.1 实现（`components/tank_scene/fish.c` / `fish.h` / `tank_scene.c`）

| 维度 | 做法 | 关键参数 |
|---|---|---|
| 俯仰 | 按速度倾斜，平滑跟随；掉头时回正 | `pitch_max` 0.50（锦鲤）/0.55（其余），`kp=4.5/s`，`pitch=atan2(vy,|vx|+8)` |
| 脊柱行波 | 每帧按精灵列求横向弯曲，头端≈0、尾端最大，波沿体长滞后 | 权重 `u²(0.4+0.6u)`，`bend_k` 4.2–4.8 rad，尾尖摆幅 0.22–0.26h，幅度随 thrust |
| 掉头 | 反向意图去抖 0.12 s 后触发；鱼体沿体轴压扁 `|cos(π·t/T)|→0` 再镜像展开 | `flip_dur` 0.55（锦鲤）/0.30（纺锤）/0.28（圆身）/0.24（细长）s |
| 景深 | `zk∈[0.82,1.06]` 慢变，透视中心 (180,170) 收拢位置与尺寸，远鱼略暗 0.84；按 zk 从远到近排序绘制 | 目标 5–14 s 重选，过渡 `kz=0.25/s` |
| 冲刺/滑行 | `thrust` 0.18↔0.92 随机切换；速度系数 `0.72+0.46·thrust`，摆尾频率 `0.65+0.55·thrust`、幅度 `0.55+0.50·thrust` | 锦鲤滑行 0.9–1.8 s / 冲刺 1.6–3.2 s；小丑等 0.35–1.1 s |
| 鱼鳍 | 精灵新增背鳍、臀鳍（体表外扩、鳍条暗纹、边缘加深）与胸鳍（贴体小椭圆、描边） | `add_fin/add_pectoral`；各形拱高 0.09–0.18h |
| 水母 | 伞盖脉动 7.5%/5.5%；触须按行相位摆动（`2.6·wf^1.5·sin(phase+row·0.16)`） | 不参与俯仰/掉头/景深漂移 |

### 16.2 绘制与性能

- 改逆映射绘制：`P = C + s·[lx·squash·heading + (ly+bend)·down]`，反解 `lx/ly` 后按列查 `bend_q[col]`（Q8）采样精灵；颜色键 0 透明，`fish_dim` 局部内联调暗。
- 首版逐像素浮点 + 跨文件调 `ts_dim565`：fish 阶段 1.23 → 3.8 ms，fps 掉到 52–85。
- 优化为 Q16 定点增量：预计算 A/B/C/D 系数，`lxq/lyq` 每像素只 `+=`，行首 `+=B_q/D_q`，列/行用 `>>16` 取整；bend 表 Q8；删除 `spr_l` 镜像缓冲（朝左直接由逆映射镜像）。
- 优化后 fish 阶段 1.3–2.0 ms/帧；实测 fps：热带 48–52、中式 55–65、加勒比 85–89、日式 104–111、北冰洋 121–124（0 warning / 0 error）。热带/中式因鱼体旋转后脏区略增比旧版低约 5–10 fps，其余持平。
- 回归：`feed 4` 2.5 s 内吃光（eaten=4）、`scare`、`pause` 冻结/恢复、`key` 正常；主题切换/轮换不变。

### 16.3 离线预览

- `tools/fish_preview.py`：生成 `art_src/preview/fish_sprites.png`（各鱼形放大 + 鳍）与 `fish_motion.png`（锦鲤 8 帧尾摆、俯仰 3 档、掉头压扁 5 帧），与 C 端同一套公式（Python 镜像实现，仅开发期核对几何/观感）。
- `tools/fish_gif.py`：在 `assets_src/zh_bg.png` 上模拟双锦鲤 60 帧并调 ffmpeg 输出 `art_src/preview/fish_motion_zh.gif`。
- `art_src/` 在 `.gitignore` 中（预览产物不入库）；`tools/fish_preview.py`、`tools/fish_gif.py` 入库（运行需系统 Python + Pillow，GIF 需 ffmpeg）。

### 16.4 仍可继续的方向（未做）

- 侧鳍/尾鳍的二次动画（胸鳍轻扇）、受光面高光渐变、鱼群间避让/追随。
- 若想进一步提热带帧率，可合并气泡/水草脏区或提高 QSPI pclk（需评估稳定性）。
