# fish_box — 1.5″ 圆屏模拟鱼缸（ESP32-S3 / ESP-IDF）

一个运行在 **ESP32-S3 + 1.5″ 360×360 圆屏** 上的桌面模拟鱼缸：

- **五个主题**：热带、中式、加勒比、日式、北冰洋；各主题有独立底图/程序化背景、鱼种与花纹、水草/珊瑚/樱花/冰棱等动态与前景元素。
- **时钟内容**：上/下滑可在「水族馆」与「时钟表盘」之间切换；内置 5 款程序化表盘（翡翠潜水 / 熊猫计时 / 八角运动 / 橡树数显 / MR-G 月山），均完整落在圆屏内，支持串口校时与 NVS 掉电保持。
- **昼夜与轮换**：虚拟时钟驱动 32 档亮度、晨昏冷暖与夜间效果；支持定时自动切换主题，设置保存在 NVS。
- **互动**：触摸点左右滑动切换（水族馆切鱼缸背景 / 时钟页切表盘）、上下滑动切换内容（水族馆 / 时钟）、点按撒食（时钟页显示时间）、双击惊鱼、长按暂停（时钟页切下一款表盘）；BOOT 键短按撒食（时钟页显示时间）、长按切换背景（时钟页外圈 12 px 可见）；带触点光环、抬指水波与名称提示条反馈。
- **水族箱渲染**：鱼群有脊柱行波、掉头、俯仰、冲刺/滑行、深度雾化、投影、群游与避让；还有气泡、焦散、波光、浮游微粒与前景遮挡。
- **串口控制台**：主题/昼夜/喂食/暂停等运行控制，以及 LCD、触摸、帧率的诊断命令。
- **离线预览工具**：`tools/` 下提供精灵、鱼群与主题动图的离屏生成脚本。

详细的实现参数、性能实测与里程碑记录归档在 [`docs/MILESTONES.md`](docs/MILESTONES.md) 和 [`docs/PLAN.md`](docs/PLAN.md)。

---

## 1. 硬件

| 部件 | 型号 / 说明 |
|---|---|
| 主控板 | Waveshare ESP32-S3-DEV-KIT-NXRX（N16R8：16 MB Flash + 8 MB Octal PSRAM） |
| 圆屏 | TK015F5785 1.5″ 360×360 圆屏，RGB565，QSPI，JD9855 驱动 |
| 触摸 | 电容触摸，CST820 @ I²C 地址 `0x15`（与 CST816/Ft5x06 寄存器兼容） |
| 按键 | 板载 BOOT 键（GPIO0，低有效） |
| 连接 | USB Type-C 供电 + 串口（CH343，115200 8N1） |

### 接线（10 线）

全部引脚宏定义在 [`components/bsp_pins/include/bsp_pins.h`](components/bsp_pins/include/bsp_pins.h)。

| 圆屏底板 GH 座 | 底板丝印 | ESP32-S3 GPIO |
|---|---|---|
| 右 6 针（QSPI 显示） | SCK | IO6 |
| | CS | IO16 |
| | D0 | IO15 |
| | D1 | IO7 |
| | D2 | IO11 |
| | D3 | IO12 |
| 左 4 针（触摸 I²C，并供屏电源） | SDA | IO4 |
| | SCL | IO5 |
| | 3V3 | 3V3 |
| | GND | GND |

> 屏背光未引出（常亮）；板载无震动马达，触摸反馈为纯软件视觉反馈。

---

## 2. 快速开始

### 2.1 准备环境

1. **ESP-IDF v6.0.1**（本项目在该版本验证）。按官方指南安装 Windows/Linux/macOS 工具链，并能在终端中运行 `idf.py`：
   - Windows 离线安装包通常自带 PowerShell 环境脚本，例如：`. C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1`
   - Linux/macOS：先执行 `source $IDF_PATH/export.sh`（路径按本机安装位置调整）
2. **ffmpeg / ffprobe** 加入 `PATH`：构建时用它们把 `assets_src/` 的图片打包为 RGB565 素材镜像。
3. （可选）做离线预览或驱动串口脚本时另需 Python 3 + `Pillow`、`numpy`、`pyserial`。
4. USB 转串口驱动（CH343）；若设备管理器里已出现 COM 口可跳过。

### 2.2 构建与烧录

```bash
git clone https://github.com/michaeldodo103/fish_box.git
cd fish_box

idf.py set-target esp32s3      # 仅首次：由 sdkconfig.defaults 生成 sdkconfig
idf.py build                   # 编译固件，并自动打包 build/assets.bin
idf.py -p COMx flash monitor   # Windows 例：COM10；Linux 例：/dev/ttyUSB0
```

- 退出串口监视器：`Ctrl+]`。
- 首次构建会下载/编译组件，耗时较长；之后增量构建很快。
- 需要单独执行时：`idf.py build` 只编译、`idf.py -p COMx flash` 只烧录、`idf.py -p COMx monitor` 只开串口。
- `sdkconfig`、`build/` 为本地生成物（已在 `.gitignore` 中），不要提交。
- 分区见 [`partitions.csv`](partitions.csv)：固件在 `0x10000`（3 MB factory），素材镜像 `assets.bin` 随 `flash` 自动写到 `0x310000`（4 MB assets）。
- 也可以直接用 VS Code + ESP-IDF 扩展打开本目录，选择目标 `esp32s3` 后使用图形界面的 Build / Flash / Monitor。

### 2.3 上电后会发生什么

1. 初始化 LCD（JD9855 QSPI，20 MHz）、触摸 I²C、BOOT 键、素材分区（AQAS 资源包，mmap 映射）、帧缓冲和场景。
2. 从 NVS（命名空间 `fishbox`）恢复上次的主题、虚拟时间、日长与轮换设置；首次启动默认：**主题热带、`tod 0.42`、`day 600`、`rotate 600 on`**。
3. 每 40 ms 轮询触摸（按住期间 20 ms）并用独立状态机识别手势，同时轮询 BOOT 键。
4. 串口（115200）出现 `fishbox>` 提示符后即可输入命令（见第 5 节）。

---

## 3. 交互操作

### 触摸（40 ms 轮询，按住 20 ms；锁定轴向后触发）

| 手势 | 判定（净位移，相对按下起点） | 效果 |
|---|---|---|
| 左滑 / 右滑 | 横向 ≥ 56 px 且横向 ≥ 1.35× 纵向 | 水族馆：切换**鱼缸背景**（左滑下一个、右滑上一个，5 个循环），显示「背景 n/5 名称」；时钟页：切换**表盘**（左滑下一个、右滑上一个，5 款循环），显示「表盘 n/5 名称」 |
| 上滑 / 下滑 | 纵向 ≥ 56 px 且纵向 ≥ 1.35× 横向 | 切换**内容**：上滑下一个、下滑上一个（水族馆 / 时钟表盘循环），显示「内容 n/2 名称」提示条 |
| 点按 | 位移 < 26 px，时长 < 2 s | 水族馆：在触点撒下 3 颗食物；时钟页：显示 `HH:MM:SS 星期` 提示条（不撒食） |
| 双击 | 两次点按间隔 ≤ 320 ms、位置差 ≤ 30 px | 水族馆：惊鱼，鱼群从触点附近散开约 2.4 s（第一次已撒的食物保留，第二次点按不再撒食）；时钟页：忽略 |
| 长按 | 位移 < 26 px 且时长 ≥ 2 s | 水族馆：暂停 / 继续；时钟页：切换到下一款表盘并显示「表盘 n/5 名称」提示条 |

- **防误触**：轴向锁定 28 px、切换阈值 56 px、主方向 ≥ 1.35× 次方向；一次按压最多触发一次切换（继续拖动不连切）；滑动触发后 250 ms 冷却；斜向抬起不触发。参数由 `gesture` 命令打印。
- **触摸反馈**：按下/移动时显示呼吸光环，抬指后按动作扩散水波（点按暖白、切背景冷蓝、长按暖金、切内容青紫、双击惊鱼冷蓝大波）；切换成功显示约 1.2 s 名称提示条（HUD，内嵌 16×16 点阵字模）。
- **X 通道兜底**：芯片长时间空闲后、触摸起始阶段可能短暂把 X 报成 1（Y 正常）。固件将 `x<=2` 的帧映射到屏幕中线 `x=180`，读到有效 X 后自动退出兜底。兜底期间横向位移恒为 0，**左右滑动自动禁用**（日志 `horizontal swipe disabled`）：水族馆可用 BOOT 长按或 `bg next` 切背景，时钟页可用长按 2 s 或 `clock style next` 切表盘；点按、双击、长按、上下滑不受影响。详见 [`docs/PLAN.md §23`](docs/PLAN.md)。

### BOOT 键（GPIO0）

- 短按：水族馆撒食 4 颗（自动落在当前主题的巡游水域内）；时钟页显示时间提示条。
- 长按 1.2 s：切换到下一个背景（时钟页同样生效，变化在表盘外圈 12 px）。

---

## 4. 主题、昼夜与时钟内容

> 「主题」是**鱼缸背景**（水族馆页左右滑动切换）；「内容」是独立于背景的页面层（水族馆 / 时钟，上下滑动切换），两者正交；时钟页左右滑动切表盘。详见 [`docs/M3.13_touch_nav_content_plan.md`](docs/M3.13_touch_nav_content_plan.md) 与 [`docs/M3.14_clock_impl_plan.md`](docs/M3.14_clock_impl_plan.md)。

| 序号 | id | 名称 | 背景 | 主要动态 |
|---|---|---|---|---|
| 0 | `tropical` | 热带 | 程序化水体/沙床/暗丘 | 水草、气泡、热带鱼群、海带前景 |
| 1 | `chinese` | 中式 | `zh_bg` 水墨底图 | 竹、荷、锦鲤、夜灯暖光、池岸芦苇 |
| 2 | `caribbean` | 加勒比 | `cb_bg` 珊瑚礁底图 | 海草、珊瑚、小丑鱼/蓝吊/笛鲷/狮子鱼/梭鱼、夜月光 |
| 3 | `japanese` | 日式 | `jp_bg` 枯山水底图 | 庭院水池锦鲤与青鳉、竹、樱花瓣、夜石灯笼 |
| 4 | `arctic` | 北冰洋 | `ar_bg` 冰架底图 | 冰藻、鳕/毛鳞鱼/红点鲑/圆鳍鱼/格陵兰鲽、水母、夜极光 |

- 虚拟一天默认 600 秒（`day` 可改），`tod` 取值范围 `0..1`（0 午夜、0.5 正午）；亮度按 32 档量化，跨档才重建静态层。
- 主题、时间、日长、轮换参数均持久化到 NVS；`cfg reset` 可恢复默认。

### 时钟内容（5 款表盘）

| 序号 | id | 名称 | 日期窗 | 特征 |
|---|---|---|---|---|
| 0 | `emerald_diver` | 翡翠潜水 | 有 | 墨绿陶瓷圈 + 放射纹盘面 + 夜光珠/倒三角 |
| 1 | `panda_chrono` | 熊猫计时 | 无 | 象牙白盘 + 黑测速圈 + 三个黑色副盘（小秒/分计/24h） |
| 2 | `octagon_sport` | 八角运动 | 有 | 八角拉丝钢圈 + 8 颗六角螺丝 + 深蓝棋盘格盘面 |
| 3 | `oak_digital` | 橡树数显 | 有 | 军绿八角切面表壳 + 4 颗斜角螺丝 + 炭黑细横纹盘面 + 3 点 LCD 日期窗 |
| 4 | `mrg_gassan` | MR-G 月山 | 有（4 点菱形窗） | 深紫钛壳外圈 + 深枪灰八边形托架 + 暗枪灰拉丝八边形表圈（细抛光倒角 + 深色晶体座）+ 4 颗十字螺丝 + 3 小盘（12 点 24h 深红环+12 棒标 / 8 点世界时间红环白字 SMTWTFS·LMH+经纬地球 / 6 点世界时间红环+12 棒标）+ 3 点金属红框 LCD（星期 + NYC/CHI）+ 4 点菱形日期窗 + 12 枚立体红框夜光时标（含 3 点、8 点完整标）+ 逐字 SDF 抗锯齿矢量字 G-SHOCK / MR-G / CASIO + 分面银色剑针/白夜光+投影 + 红秒针 |

- 表盘由程序化 SDF 烘焙进静态层（无图片素材），圆心 (180,180)：所有表盘外缘控制在圆屏可见区（r≈172 px）内，避免边缘被圆屏裁切——翡翠潜水 / 熊猫计时为圆形外径 168；八角运动平边 163、八个斜角沿 R=170 收圆；橡树数显八角表壳平边 156（外接半径 168.8）；MR-G 月山为八边形表圈（apothem 153.5，顶点 r≈166.2）+ 紫壳外缘 170.8。指针每秒重绘，时钟页空闲时零推屏。
- **切换表盘**：时钟页左右滑动（左滑下一款 / 右滑上一款，循环），或长按 2 s；提示条显示「表盘 n/5 名称」。时钟页切背景用 BOOT 长按或先下滑回水族馆。
- **未校时**：指针停在 10:10 展示位、日期窗显示 `--`，进入时钟页会提示「时间未设置」。
- **校时**：`time set 2026-12-28 20:30:00`（本地 UTC+8）或 `time set <epoch>`；也可在电脑上运行 `python tools/time_sync.py COM10` 一步同步（需 pyserial）。
- **掉电保持**：校时立即写入 NVS，运行中每 5 分钟落盘一次；无电池 RTC，断电期间时间不走，上电后从断点继续（日志 `time restored from nvs (may be stale)`），长期使用建议重新校时。
- **昼夜联动**：`clock tod on`（默认）时时钟页背景亮度跟随真实时间（跨日自动重烘日期窗）；`clock tod off` 改用虚拟昼夜（`tod` 命令），切回水族馆会恢复原虚拟时间。

---

## 5. 串口控制台命令

连接 115200 8N1，提示符为 `fishbox>`，输入 `help` 可查看列表。

### 运行控制

| 命令 | 说明 |
|---|---|
| `id` | 打印芯片 / Flash / PSRAM / LCD / 触摸 / 引脚信息 |
| `scene` | 打印当前状态：fps、虚拟时间、亮度档、鱼/气泡/食物/植物数量、主题、轮换、内容/表盘/时间有效性，以及各阶段耗时与推屏量 |
| `theme` / `bg` | 列出所有背景；`theme 1`、`theme chinese`、`theme next` 切换背景（`bg` 为同义别名） |
| `content` | 列出/切换内容：`content 0`（水族馆）、`content 1`（时钟）、`content clock`、`content next\|prev` |
| `clock` | 表盘与时钟状态；`clock style next` / `clock style panda_chrono` 切表盘；`clock tod on\|off` 背景是否跟随真实时间 |
| `time` | 查看/设置时间：`time`、`time set 2026-12-28 20:30:00`、`time set <epoch>`；也可用 `tools/time_sync.py` |
| `gesture` | 打印手势阈值/状态；`gesture sim left\|right\|up\|down\|tap\|double\|long` 注入合成手势验证链路；`gesture hud [文本]` 测试名称提示条 |
| `tod [0..1]` | 设置虚拟时间，例如 `tod 0` 看午夜、`tod 0.5` 正午 |
| `day [10..86400]` | 设置虚拟一天对应多少现实秒（默认 600） |
| `rotate [秒\|off]` | 自动轮换主题间隔（默认 600 s，5–86400）；`rotate off` 关闭 |
| `feed [n]` / `feed x y [n]` | 撒食（默认 4 颗，最多同时 12 颗；指定坐标时自动夹到当前主题水域） |
| `scare [x y]` | 从指定点/随机点惊鱼，持续约 2.4 s |
| `pause [on\|off]` | 暂停/继续（不带参数为切换） |
| `cfg [reset]` | 查看 NVS 设置；`cfg reset` 清空并恢复默认 |
| `key` | 读取 BOOT 引脚电平与短按/长按事件计数 |
| `selftest` | 重跑一轮 LCD 自检图样 |
| `demo [secs]` | 播放精灵演示动画（默认 20 s，3–60），结束自动回场景 |
| `fps [frames]` | 跑渲染帧率基准（默认 240 帧），打印 avg/min/max 与全屏推送耗时 |

### 触摸与显示诊断

| 命令 | 说明 |
|---|---|
| `scan` | 扫描 I²C 总线查找触摸芯片 |
| `touch` | 等待最多 3 秒，打印一次触摸坐标 |
| `tfx [x y] [kind]` | 手动触发触摸反馈水波（`kind`：0 点按 / 1 切背景 / 2 长按 / 3 切内容 / 4 双击惊鱼） |
| `traw [secs]` | 连续 dump 触摸原始寄存器（默认 8 s） |
| `tdump` / `tclear` | 打印 / 清空板端记录的触摸原始采样（最多 600 条） |
| `treg <reg> [val]` | 读取或写入触摸寄存器（`reg`/`val` 支持十六进制） |
| `tregs [start] [count]` | 批量导出触摸寄存器 |
| `tinitft` | 重新写入官方 ft5x06 阈值组 `0x80..0x89` 并校验回读（诊断用） |
| `render on\|off` | 关闭/打开画面刷新（关闭后仅 `ts_step` 不跑，用于测量其他部分） |

---

## 6. 目录结构

```
fish_box/
├── main/
│   ├── main.c              # 启动流程、触摸轮询/手势、主循环
│   └── cmd_console.c       # 串口控制台命令
├── components/
│   ├── bsp_pins/           # 引脚定义
│   ├── bsp_lcd/            # JD9855 QSPI LCD 初始化与刷屏
│   ├── bsp_touch/          # CST820 触摸 I²C 驱动与自愈
│   ├── bsp_button/         # BOOT 按键消抖/短按长按
│   ├── tank_assets/        # AQAS 素材包读取（mmap）
│   ├── tank_render/        # PSRAM 帧缓冲、脏区合并、分带 DMA 推屏
│   └── tank_scene/         # 场景引擎、主题（theme_*.c）、鱼群（fish.c）、表盘（clock_face.c）、触摸反馈
├── assets_src/             # 主题底图（360×360 PNG）
├── tools/                  # 素材打包、表盘/鱼群离线预览、串口小工具（含 time_sync.py）
├── docs/                   # 计划、里程碑归档、硬件归档、外壳/光学设计
├── partitions.csv          # NVS / phy_init / factory 3 MB / assets 4 MB
└── sdkconfig.defaults      # 默认编译配置（PSRAM、Flash、CPU 240 MHz 等）
```

---

## 7. 自定义与二次开发

- **更换背景图**：替换 `assets_src/` 下对应图片（推荐 360×360 PNG）：
  `zh_bg.png`（中式）、`cb_bg.png`（加勒比）、`jp_bg.png`（日式）、`ar_bg.png`（北冰洋）；热带使用程序化背景。修改后直接 `idf.py build`，打包步骤会自动检测变化并重新生成 `build/assets.bin`，再 `idf.py -p COMx flash` 即可。素材缺失时自动降级为程序化背景。
- **调整鱼群/主题**：主题参数在 `components/tank_scene/theme_*.c`；鱼种绘制、花纹与游动行为在 `fish.c` / `fish.h`；场景引擎、渲染顺序、触摸反馈在 `tank_scene.c`。
- **引脚/频率**：改接线看 `components/bsp_pins/include/bsp_pins.h`；QSPI 时钟在 `bsp_lcd.c`（当前 20 MHz，实测帧率有余量）。
- **离线查看效果**（不占用设备）：

  ```bash
  py -3 tools/roster_gif.py tropical --still   # 单主题静帧；不带 --still 生成 GIF（需 ffmpeg）
  py -3 tools/roster_gif.py all                # 全部主题走位图/静帧/GIF
  py -3 tools/fish_preview.py                  # 精灵放大表与分解帧
  py -3 tools/fish_gif.py                      # 双锦鲤 GIF
  py -3 tools/jelly_gif.py                     # 双水母 GIF
  py -3 tools/clock_face_preview.py            # 5 款表盘离线预览（含指针），输出到 art_src/preview/clock_*.png
  ```

  预览输出到 `art_src/preview/`（已在 `.gitignore` 中）。依赖：Pillow、numpy、ffmpeg。
- **串口小工具**（需 `pyserial`，可用 ESP-IDF 自带 Python 环境）：

  ```bash
  python tools/serial_nr.py COM10 "scene" "theme 3" wait=1.0        # 不复位，发送命令并抓回显
  python tools/serial_probe.py COM10 8 --no-reset "id"             # 可选复位并抓启动日志
  python tools/time_sync.py COM10                                  # 用电脑时间校时并回读确认
  ```

---

## 8. 常见问题与已知限制

- **黑屏 / 无显示**：确认 QSPI 10 线接线、3V3 供电与屏幕型号（JD9855 序列，20 MHz QSPI）；可先用 `selftest` 看自检图样。
- **串口没有 `fishbox>`**：确认端口号正确、波特率 115200；Windows 需安装 CH343 驱动；Linux 确认对 `/dev/ttyUSB*` 有权限。
- **构建报缺少 ffmpeg/ffprobe**：把 ffmpeg 加入 `PATH` 后重新 `idf.py build`。
- **触摸光环只出现在屏幕中线附近**：空闲后触摸起始阶段触摸芯片可能把 X 短暂报成 1，固件已将其映射到中线 180（光环仍随 Y 变化，点按/双击/长按/上下滑可用，但**左右滑在兜底期间禁用**）；持续触摸后 X 通常自动恢复，日志会打印 `touch X restored`。若长期只有中线，可检查/重新插拔触摸 FPC 排线，或水族馆用 BOOT 长按 / `bg next` 切背景、时钟页用长按 2 s / `clock style next` 切表盘。
- **无震动反馈**：板子没有震动马达，当前为纯软件视觉反馈；如需震动需外接马达并由 GPIO 驱动。
- **背光/亮度**：背光引脚未引出（常亮），无软件背光调光；画面亮度档是渲染层的昼夜调光。
- **未读 IC ID**：屏幕按 JD9855 驱动；若换成 ST77916 等同尺寸屏需改初始化序列。
- **暂停状态不持久化**：重启后回到运行状态；主题/内容/表盘/时间/日长/轮换会恢复。
- **时钟时间不准**：无电池 RTC，断电期间不走时；上电后为断电前保存的时间（stale），需重新 `time set` 或 `time_sync.py`；长时间运行会有内部 RC 振荡器漂移，建议偶尔校时。
- **切换表盘/背景有短暂重烘**：表盘切风格约 60–95 ms（第 5 款 MR-G 月山细节密集，优化后约 515 ms，旧版 825 ms），切背景或亮度跨档约 130–180 ms（一次性重建静态层），完成后静止画面零推屏；前 4 款表盘为去标识化原创风格，不含任何品牌标识；第 5 款 `mrg_gassan` 按用户要求 1:1 复刻卡西欧 MR-G MRG-G2000GA-1ADR（月山贞伸合作款）外观，盘面含 G-SHOCK / MR-G / CASIO 字样，仅供个人项目使用，请勿商用或分发。
- 当前 20 MHz QSPI，帧率余量充足；30/40 MHz 未启用（需评估信号完整性）。

---

## 9. 参与开发

- 欢迎通过 **Issue** 反馈问题、提出主题/鱼种/效果想法；通过 **Fork + Pull Request** 提交改进。
- 提交前建议自测：`idf.py build` 0 warning / 0 error；串口回归 `theme 0..4`、`bg next`、`gesture sim left/right/up/down/tap/double/long`、`scene`、`feed 4`、`scare`、`pause on/off`、`key`；改动渲染/场景时对比 `scene` 中各主题 fps 与压屏像素占比。
- 文档：开发计划与决策见 [`docs/PLAN.md`](docs/PLAN.md)，详细实测数据见 [`docs/MILESTONES.md`](docs/MILESTONES.md)，硬件资料见 [`docs/TK015F5785_接线与驱动归档.md`](docs/TK015F5785_%E6%8E%A5%E7%BA%BF%E4%B8%8E%E9%A9%B1%E5%8A%A8%E5%BD%92%E6%A1%A3.md)，外壳与光学方案见 `docs/M4_*`。
- 当前仓库未声明开源许可证；若计划正式发布或接受较大规模的外部贡献，建议补充合适的 `LICENSE`。
