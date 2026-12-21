# fish_box — 1.5″ 圆屏模拟鱼缸（ESP-IDF / 五主题 / M3 交互）

硬件：Waveshare ESP32-S3-DEV-KIT-NXRX（N16R8，16 MB Flash + 8 MB Octal PSRAM）+ TK015F5785 1.5″ 圆屏（360×360 RGB565，QSPI，JD9855 驱动，触摸 I²C）。
工具链：ESP-IDF v6.0.1 + VS Code（ESP-IDF 扩展）。方案与里程碑见 `docs/PLAN.md`。

## 接线（10 线，全部宏在 `components/bsp_pins/include/bsp_pins.h`）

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

## 编译 / 烧录 / 看日志

PowerShell 里先激活本机 IDF 环境（每开新窗口一次）：

```powershell
. C:\Espressif\tools\Microsoft.v6.0.1.PowerShell_profile.ps1
cd D:\esp_project\fish_box
```

```powershell
idf.py build                      # 仅编译
idf.py -p COMx flash monitor      # 烧录并打开串口（COMx 用设备管理器里的 CH343 口，115200）
```

或者在 VS Code：打开本目录 → ESP-IDF 扩展选择 `esp32s3` 目标 → Build / Flash / Monitor。

## 上电后会自动做什么

1. 初始化 LCD（JD9855 厂商序列，20 MHz QSPI，轮询直发）、触摸 I²C、BOOT 键（GPIO0）、`assets` 分区素材（AQAS 资源包，mmap 映射）、渲染帧缓冲、场景。
2. 从 NVS（`fishbox`）恢复上次主题 / 昼夜 / 日长 / 轮换间隔，无记录则回默认：主题 **热带**、`tod 0.42`、`day 600`、`rotate 600 on`。
3. 每 40 ms 轮询触摸并识别手势：点按撒食、滑动惊鱼、长按 2 s 暂停/继续；同时轮询 BOOT 键：短按撒食、长按 1.2 s 切下一主题。
4. `selftest` / `fps` / `demo` 均为按需命令，结束后自动全屏重绘回当前主题。

## 素材管线（P1）

- 源图放 `assets_src/`（当前 4 张 360×360：`zh_bg` 中式 / `cb_bg` 加勒比 / `jp_bg` 日式 / `ar_bg` 北冰洋），AI 生成候选与预览在 `art_src/`。
- `idf.py build` 自动调用 `tools/asset_pack.py`（ffmpeg 解码 + RGB565 + Bayer 抖动）生成 `build/assets.bin`；`idf.py flash` 会把素材镜像一并写到 `0x310000`（4 MB `assets` 分区）。
- 换图：替换 `assets_src/zh_bg.png` → `idf.py -p COMx flash`（素材未变时不会重复打包）。

## 串口命令（提示符 `fishbox>`）

| 命令 | 作用 |
|---|---|
| `help` | 列出命令 |
| `id` | 芯片 / Flash / PSRAM / LCD / 触摸 / 引脚信息 |
| `selftest` | 重跑一轮 LCD 自检图样 |
| `scan` | 扫描 I²C 总线（找触摸芯片地址） |
| `touch` | 等待最多 3 秒，打印一次触摸坐标 |
| `traw [secs]` | 连续 dump 触摸原始寄存器（批量读 + 逐字节读对照） |
| `tdump` | 打印板端记录的触摸原始采样（最多 600 条） |
| `tclear` | 清空触摸采样记录 |
| `fps [frames]` | 跑 M1 动态帧率测试（8 个 24px 精灵 + 渐变背景，默认 240 帧），串口打印 avg/min/max 与整帧全推耗时 |
| `demo [secs]` | 播放 M1 精灵演示动画（默认 20 秒，3~60），结束后自动回水族箱 |
| `scene` | 打印水族箱状态（fps、虚拟时间、亮度档、鱼/气泡/植物数、主题、轮换）及 perf/phase/lcd 分段耗时 |
| `tod [0..1]` | 设置虚拟时间（0=午夜，0.5=正午），例：`tod 0` 看夜景、`tod 0.42` 回白天 |
| `day [秒]` | 设置虚拟一天的现实秒数（默认 600，范围 10~86400） |
| `theme` | 列出主题（序号 / id / 中文名 / 背景来源 / 当前） |
| `theme <序号\|id\|next>` | 切换主题，例：`theme 1`、`theme chinese`、`theme next` |
| `rotate [秒\|off]` | 定时自动轮换主题（默认 600 s，范围 5~86400，`rotate off` 关闭） |
| `feed [n]` / `feed x y [n]` | 撒食物（默认 4 颗，最多同时 12 颗；坐标自动夹进当前主题鱼巡游区） |
| `scare [x y]` | 惊鱼：鱼从该点散开约 2.4 s（水母不受影响） |
| `pause [on\|off]` | 暂停/继续模拟（不带参数=切换）；暂停时鱼/气泡/食物/虚拟时钟冻结，仍渲染 |
| `cfg [reset]` | 显示当前 NVS 设置；`cfg reset` 清除 NVS 并恢复默认（主题 0 / tod 0.42 / day 600 / rotate 600 on） |
| `key` | 读取 BOOT 键电平（0=按下）与短按/长按计数 |

## M0 验收清单

| # | 检查 | 通过标准 |
|---|---|---|
| 1 | 串口启动日志 | 出现 `LCD ready: JD9855 QSPI ...` 与 `touch ready at 0x..` |
| 2 | 自检图样 | 全部图样正常、圆外纯黑、无花屏/撕裂 |
| 3 | `id` | PSRAM 约 8 MB，引脚与上表一致 |
| 4 | `scan` / `touch` | 能找到触摸地址，点屏打印坐标 |
| 5 | 连续运行 10 分钟 | 不花屏、不重启、日志无 `timeout` / `failed` |

## M1 渲染引擎（已验证）

- 组件 `components/tank_render`：PSRAM 360×360 RGB565 整帧缓冲（259,200 B），`tr_fill / tr_fill_rect / tr_blit(color-key 透明)` 自动标脏，`tr_flush()` 只推脏区并按 40 行分带 DMA，圆外像素在 flush 时强制写黑。
- 实测（20 MHz QSPI）：12px 精灵 240 帧 `avg=19.41ms → 51.5 fps`；24px 精灵 360 帧（上电演示）`avg=23.76ms → 42.1 fps`，`min=11.00ms`，`max=35.00ms`，整屏全推 `full_flush≈38.5ms`。验收门 25 fps 已通过。
- 复现：串口输入 `fps 240`（约 5 秒跑完并打印结果）。

## M2 水族箱场景（五个主题，运行中）

- 组件 `components/tank_scene`：引擎（昼夜/脏区/静态层缓存/推屏/主题切换/轮换）+ 主题表 + `fish.c`（纺锤 / 锦鲤 / 圆身礁鱼 / 细长小鱼 / 水母）+ 共享内部头。
- 主题（`theme <序号|id>` 切换，`rotate` 定时轮换，默认 600 s）：

| 序号 | id | 名称 | 背景 | 动态元素 |
|---|---|---|---|---|
| 0 | `tropical` | 热带 | 程序化水体/沙床/暗丘 | 9 水草、14 气泡、5 条热带鱼 |
| 1 | `chinese` | 中式 | `zh_bg` 水墨底图 | 2 竹、3 荷、6 气泡、4 锦鲤、夜灯暖光 |
| 2 | `caribbean` | 加勒比 | `cb_bg` 珊瑚礁底图 | 3 簇海草、10 气泡、2 小丑鱼+2 蓝吊+2 笛鲷、夜间月光蓝 |
| 3 | `japanese` | 日式 | `jp_bg` 枯山水底图 | 2 竹、12 樱花花瓣、4 气泡、2 锦鲤+4 青鳉、夜石灯笼暖光 |
| 4 | `arctic` | 北冰洋 | `ar_bg` 冰架底图 | 3 缕冰藻、6 气泡、2 鳕鱼+2 红点鲑+2 水母、夜极光冷绿 |

- 素材底图经 `assets` 分区 mmap 零拷贝映射，按 32 档昼夜调光；素材缺失自动降级程序化背景。
- 昼夜：虚拟时钟默认 1 天 = 600 s（0.32 夜 ~ 1.0 午），量化 32 档，跨档才重建静态层并全屏刷新。
- 帧率（20 MHz QSPI，轮询直发 + 分带脏区）：热带 55、中式 62~76、加勒比 86~106、日式 105~129、北冰洋 126~153 fps，0 warning / 0 timeout。

## M3 交互（已完成）

- **喂食**：`ts_feed` / `ts_feed_auto` 最多同时 12 颗 3×3 暖色颗粒，先沉降（≥0.45 s 才可被吃），落底后停留约 30 s；鱼群（水母除外）锁定最近颗粒加速 2.2× 靠近，9 px 内吞下，每颗间隔 0.6 s 逐颗吃。
- **惊鱼**：`ts_scare` 使鱼向远离该点方向加速 2.7× 散开 2.4 s。
- **暂停**：`ts_set_paused` 冻结鱼、气泡、食物、植物摆动与虚拟时钟（`dt=0`），仍持续渲染推屏；主题轮换照常按现实时间进行。
- **BOOT 键**（新增 `components/bsp_button`，GPIO0 低有效，25 ms 消抖）：短按撒食 4 颗（鱼巡游区自动定位），长按 1.2 s 切下一主题；`key` 可查电平与计数。
- **触摸手势**（40 ms 轮询，按位移/时长判定）：点按撒食 3 颗、滑动 ≥26 px 惊鱼、长按 ≥2 s 切换暂停。因本机触摸 X 轴卡 1 的硬件缺陷，点按/惊鱼在 X≤2 时自动用屏幕中线 x=180 兜底（Y 仍精确）。
- **NVS 持久化**（命名空间 `fishbox`）：主题、虚拟时间 tod、日长、轮换间隔与开关；修改即保存，重启自动恢复；`cfg reset` 恢复默认。
- 实测（COM10）：`feed` 后 1~2 s 内 4~6 颗被吃光（撒食后 3 s 内鱼群靠近达标）；暂停时食物/时钟完全冻结，恢复后 1.3 s 吃完；改设置后断电重启 5 项全部恢复，`cfg reset` 后重启回默认；五主题 fps 热带 55 / 中式 70 / 加勒比 97 / 日式 113 / 北冰洋 112，0 warning / 0 error。

## 已知事项

- 未做 IC ID 读回：JD9855 QSPI 读 ID 帧不适用 esp_lcd `rx_param`，且同型号屏已确认是 JD9855；若黑屏再切 ST77916 方案。
- 背光未引出（常亮），无软件调光。
- 当前 20 MHz QSPI；帧率充足，30/40 MHz 留作余量选项（未改）。
- 主题 / 昼夜 / 日长 / 轮换已存 NVS（`cfg` 查看、`cfg reset` 恢复默认）；暂停状态不持久化。五个主题（热带/中式/加勒比/日式/北冰洋）已全部完成。
- **触摸 X 轴间歇异常**：CST816@0x15，Y 精确（中心 180）、I²C 读稳定，但 X 反复冻结在 1（偶发 358），重新插拔 FPC 只短时恢复，按压 FPC/玻璃也无法稳定恢复 → 判定为触摸面板/FPC 接触或硬件缺陷，建议联系卖家换屏；交互兜底用 BOOT(GPIO0) 按键。详见 `docs/PLAN.md §11.3`。
