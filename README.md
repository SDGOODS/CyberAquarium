# CyberAquarium · 赛博鱼缸

> **已上架谷仓开放平台 · [sdgoods.ai](https://sdgoods.ai)** —— 搜索「赛博鱼缸」，点安装即可体验，无需编译。
> 当前版本 **v1.2.8**

把 [clocteck/holocubic-apps](https://github.com/clocteck/holocubic-apps) 的
**CyberAquarium** 从 HoloCubic（320×240 横屏 Lua 应用）移植到
**谷仓次元屏**（ESP32-S3 + 360×360 圆屏 + LVGL 8.3.11）的完整固件工程。

原项目是 Lua 脚本 + 宿主扩展 API，和本平台的 C + LVGL 之间没有可复用的运行时，
所以**渲染层按圆屏重写，美术资源 100% 原样复用**（离线 1.5x 烘焙，没有重画）。

## 安装

**已在谷仓开放平台上架：[https://sdgoods.ai](https://sdgoods.ai)**

打开平台 → 应用市场搜索「**赛博鱼缸**」→ 点安装。平台会把应用包写到设备、并自动补齐引导层，
不需要自己编译、也不用接线。装好后从启动器进入即可。

- 当前版本：**v1.2.8**
- 适用硬件：谷仓次元屏（ESP32-S3-R8，16MB flash + 8MB PSRAM，360×360 圆屏）
- 包体：单个 `app.bin`，**8.44 MiB**（四种画风的素材全量内嵌，所以偏大）

> 想改代码自己编译 → 见下方「构建」；想手动烧录 → 见「构建 → 烧录」（首次要带上引导层）。

## 四种画风

| NEON（默认） | PIXEL |
|---|---|
| ![neon](docs/screenshots/style_neon.jpg) | ![pixel](docs/screenshots/style_pixel.jpg) |

| LINE | REEF |
|---|---|
| ![line](docs/screenshots/style_line.jpg) | ![reef](docs/screenshots/style_reef.jpg) |

- **NEON**：霓虹描边鱼 + 发光水面 + 珊瑚海草（9 种鱼，从 226 帧素材里挑的 6 帧循环）
- **PIXEL**：Q 版像素鱼（鲸鲨 / 小丑鱼 / 蝠鲼 / 旗鱼 / 锦鲤 / 月亮鱼 / 水母）
- **LINE**：纯黑底 + ASCII 字符画鱼（`><((o)>`、`/^\`），保留原项目的 12×18 字格
- **REEF**：写实水草缸照片背景 + 13 种热带鱼

长按 0.7 秒切下一画风，也可以在设置面板里换。

## 交互

| 操作 | 效果 | 判定 |
|---|---|---|
| **甩一下设备** | 钓鱼动作：抛竿 / 提竿 / 收线（按当前阶段） | 连续两帧 ≥0.40g 且峰值 ≥0.70g，或单帧 ≥1.30g |
| 点按任意位置 | 在对应水平位置撒 6 粒饵（钓鱼开着也照样喂） | 位移 < 26px |
| 长按 0.7 秒 | 切换画风 | 按住 ≥700ms 且位移 < 26px |
| 上滑 | 呼出设置面板 | 底部 120px 内 28px / 其它位置 64px |

晃动判定（`ui_aquarium.c` 的 `shake_update()`，纯函数，串口 `w` 自证 16/16）：

- 只读**加速度计模长**（`sdgoods_hw_gyro()` 实际读的是 QMI8658 的 AX/AY/AZ）。
  静止时模长就是 1g，但实测随摆放姿态在 **23~31** 之间变（轴灵敏度误差），所以阈值
  一律按**基线的比例**算，不写死单位；
- 采样只有 ~22Hz，一次短促甩腕只有 2~4 个点，所以判据是：
  - **连续两帧**偏离 ≥0.40g 且峰值 ≥0.70g，或
  - **单帧**偏离 ≥1.30g（很狠的一甩）；
  两条都还要求**帧间变化 ≥0.40g** —— 慢慢把设备转个方向时模长也会变，但每帧只变
  一点点，靠这一条挡住。实测「点屏幕」单帧 0.87g、「轻轻动一下」连续 4 帧 0.61g
  都过不了（串口 `w` 里有这两条样本）；
- **一次晃动只出一次动作**：触发后「解除武装」，恢复有两条路（任一成立即可）：
  - 连续 **3 帧**偏离回落到 **0.12g** 以内（≈0.135s，比一次振动的半个周期长）——
    也就是「手停住了」，正常甩完自然会有；
  - 触发后 **1.5s** 兜底强制恢复 —— 保证「再甩一定能再动」，不会永久卡死；
- 点按后 0.3s 内不判晃动；开机/恢复后有 0.5s 基线预热。

想调灵敏度就改 `SHAKE_DEV_G` / `SHAKE_PEAK_G`（越小越灵敏）。串口 `i` 会打一行
`imu stats peak/maxrun/jerk/trig/frames/armed/blocked/lowrun/rearm`：`frames` 是偏离超阈值的
帧数、`armed` 是其中「允许触发」的帧数 —— **armed 远小于 frames 就说明恢复条件卡住了**，
这条统计就是为此加的。甩两下再发 `i` 就能看到自己这一甩有多重；真触发时日志会打
`shake -> cast (peak 0.90g)`。

上滑判定（`ui_aquarium.c` 的 `swipe_up_hit()`，纯函数，串口 `g` 自证 11/11）：

- 起点在**底部 120px** 内 → 只需向上 **28px**；起点更高 → 要 **64px**；
- 必须**竖向为主**（`|dy| > |dx|`），底部横向抖一下不会开面板；
- **松手时再判一次**：22fps 采样对快速一划只抓得到两三帧，靠这一条兜住"划太快没被采到"。

## 设置面板

![fish](docs/screenshots/panel_fish.jpg) ![setup](docs/screenshots/panel_setup.jpg)

**FISH** — 当前画风的全部鱼种，圆形缩略图网格。点一下开/关这条鱼，青色边框 = 池子里有它；
标题 `9/9` 是"启用种类数 / 总数"。

**SETUP** — 三行步进器：

| 项 | 范围 | 说明 |
|---|---|---|
| COUNT | 选中种类数 ~ 14 | 缸里总共几条鱼。**下限 = 当前选中的种类数** |
| PLANTS | 0–6 | 水草簇数（LINE / NEON 的程序化水草；PIXEL / REEF 用现成美术，不跟随） |
| FEED | OFF/30s/90s/5m | 自动投喂间隔（钓鱼开启时自动停） |
| FISHING | OFF/1/2/3 | 钓鱼开关兼难度档，默认 **3**（窗口 1.5s，最友好） |

两页共用**底部按钮条**（拇指最近处）：左边切页，右边 `CLOSE`。改动即时生效并写入 NVS，
每种画风一套参数、互不干扰。

## 钓鱼小游戏

移植自上游 `fishing.lua`。**一个动作**走完全流程：**晃一下设备** = 按当前阶段该做的事
（点屏幕是喂鱼，和钓鱼互不干扰）。

| 阶段 | 玩家看到 | 晃一下 |
|---|---|---|
| idle | 竿横在水线上，饵挂在钩上 | 抛竿（竿长/线长随机） |
| cast 0.7s | 饵沿弧线飞出去，入水起涟漪 | 收线 |
| wait | 每 `first_wait + wait×(0.7~1.7)` 秒挑一条鱼来闻饵 | 收线 |
| hooked | 鱼叼住饵、竿尖抖两下、嘴边喷碎屑；**限时窗口** | **提竿**（唯一得分机会） |
| 窗口超时 | 鱼跑了，饵还在水里 | 收线 |
| lift 1.1s | 鱼被拉出水面 → 抛物线飞向右上计数板，边飞边缩小 | 无（等动画） |
| 计数 | 鱼飞进计数板就**从缸里消失**（整缸少一条），计数 +1 并闪一圈光晕 | 无 |

三档难度（`FISHING` 行）：

| 档 | 提竿窗口 | 首竿等待 | 换鱼间隔 | 咬钩系数 |
|---|---|---|---|---|
| 1 | 0.56 s | 2.05 s | 1.8 s | 0.69 |
| 2 | 1.0 s | 0.4 s | 1.35 s | 0.85 |
| 3（默认） | 1.5 s | 0 s | 1.0 s | 1.0 |

咬钩概率 `(0.77 + 0.05×饥饿度) × 系数`，鱼嘴要进到饵 14px 内并待够 0.22 秒才掷骰子
（没有这 0.22s，鱼一进圈就必咬，看不到"试探"的过程）。

![fishing](docs/screenshots/fishing_hooked.jpg) ![fly](docs/screenshots/fishing_fly.jpg)

**钓到的鱼会被移出鱼缸，30 秒后自己游回来**（和上游一致；上游是 15s，这里放宽到 30s）。
飞进计数板的那一刻从鱼群里摘掉这条鱼（整缸少一条，`nfish` 减一），
到点时从屏幕**左或右边缘之外**游进来，游进可活动区后重新加入巡游和避让。
等待期间打开面板改参数不会让鱼"提前回来"（归队名额单独记账）；
如果把该鱼种取消选中，它就作废不再回来。

钓到的累计条数存在 NVS（`aqua/fcount`），重启不丢。

### 触摸热区

圆屏边角的触摸有非线性偏差（贴边处报点上飘十几像素），所以每个可点控件拆两层：
**视觉层**（圆角描边，不可点）+ **透明热区**（更大，只有它接事件）。

| 控件 | 视觉 | 热区 | 备注 |
|---|---|---|---|
| 鱼种格 | 52×52 圆 | **整块网格一个热区** | 按最近格心取整，4px 格缝与网格外扩 6px 都算数；最后一行空位是死区 |
| 步进键 −/+ | 44×44 | 54×54 | 行距也是 54，上下热区正好相接、不重叠 |
| 底栏切页 / 关闭 | 96×46 | 104×56 | 两键热区在 12px 间距里正好相接，中间没有死缝 |

热区不是越大越好：超过"相邻间距"就会重叠，点 A 触发 B，比点不到更糟。边界可直接查（串口 `h`）：

```
hit zones: grid rows3 bottom=262, bar y=[263..319], step=54 pitch=54
```

## 硬件与固件

- 目标：ESP32-S3-R8（16MB flash + 8MB PSRAM），**360×360 圆形 ST77916**
- 固件 **8.44 MiB / 8,852,240 B**（app 分区 15.8 MiB，余 47%）
- 帧率 **21~22 fps**：绘制 16ms + LVGL 整屏 flush 29ms = 45ms/帧，是平台显示栈的结构上限

## 构建

需要 ESP-IDF **v5.5**：

```bash
idf.py set-target esp32s3
idf.py build            # 组件管理器会按 dependencies.lock 拉 LVGL
```

也可以显式指定 Python 环境与构建目录：

```bash
PYENV=$HOME/.espressif/python_env/idf5.5_py3.13_env
"$PYENV/bin/python" "$IDF_PATH/tools/idf.py" -B build_aqua build
```

> CI 配置在 `docs/ci/`（`build.yml` / `release.yml`）。放到 `.github/workflows/` 即可启用；
> 推回时需要一个带 `workflow` 权限的令牌。

### 烧录

单应用直启固件，**首次**需要连引导层一起写：

```bash
python -m esptool --chip esp32s3 -p /dev/cu.usbmodemXXXX -b 921600 \
  --before default_reset --after hard_reset write_flash \
  --flash_mode dio --flash_size 32MB --flash_freq 80m \
  0x0      platform/prebuilt/bootloader.bin \
  0x8000   platform/prebuilt/partition-table.bin \
  0x10000  build_aqua/AQUARIUM.bin \
  0xff1000 build_aqua/ota_data_initial.bin
```

之后只改应用，写 `0x10000` 一个区域即可。

> ⚠️ 若设备上跑着带启动器的多应用固件，不要直接 `idf.py flash` 覆盖引导层，
> 详见 `docs/SINGLE_APP_FIRMWARE.md`。

## 串口调试

应用层覆盖了平台的 `sdgoods_console_ext_cmd` 弱符号（115200）：

| 键 | 作用 |
|---|---|
| `n` | 切下一画风 |
| `f` | 投喂一次（画面中央） |
| `p` / `o` / `q` | 开面板 / 开面板并切到 SETUP / 关面板 |
| `t` | 数量 +1（在 [选中种类数, 14] 里循环） |
| `k` | 逐帧打印 dt / 绘制耗时 / 位移 / 速度 / 姿态序号（60 帧自停） |
| `y` / `u` | 取消缸里第一种鱼 / 重新全选 |
| `j` | 钓竿动作（与「晃一下」等价；合成触摸/晃动都不便自动化，留个串口入口） |
| `d` | 钓鱼档位循环 OFF→1→2→3 |
| `b` / `v` | 立刻钓走 0 号鱼（验证"移缸 + 倒计时"）/ 把归队倒计时清零（立刻看它游回来） |
| `w` / `i` | 晃动判定自证（12 条样本）/ 连打 90 帧 IMU 原始值 + 见过的最猛一帧（标定用） |
| `g` | 上滑判定自证（11 条样本） |
| `h` | 网格热区换算自证（12 条样本）+ 三块热区边界 |
| `c` / `R` / `s` | 控制中心 / 重启 / 截屏（平台自带） |

每次 `spawn` / `apply` 都会打一行 `n=.. pool=.. pend=.. kinds=..`，用来核对"缸里到底是谁"。
钓走一条会打 `catch idx=.. kind=.. -> n=.., back in 30s (left|right edge)`，
归队打 `return kind=.. from left|right n=.. (x,y)`，进场完成打
`enter done kind=.. at (x,y)` —— 三行日志就能自证整条链路。

`tools/aqua_shot.py` 可以在**同一条串口会话**里"发命令 + 截屏"（`screenshot_recv.py --pre`
是两次独立进程，抓不到投喂这类瞬时状态）。

## 代码结构

```
main/apps/aqua_assets.c   包解析 + 透明 blit + 精灵 → lv_img_dsc_t
main/apps/aqua_scene.c    鱼群模拟（巡游/避让/追食/边界）+ 四种背景 + 参数与 NVS
main/apps/aqua_panel.c    设置面板（FISH 网格 / SETUP 步进器）
main/apps/aqua_fishing.c  钓鱼状态机 + 竿/线/饵/水花/计数的程序化绘制
main/apps/ui_aquarium.c   LVGL canvas、触摸手势、画风切换、串口调试键
main/assets/sprites.bin   4.5 MB 精灵包（EMBED_FILES 进 rodata，含 41 张 40×40 缩略图）
main/assets/backdrops.bin 2.0 MB 背景包
```

渲染走「整屏 canvas + 直接写 PSRAM 缓冲」：稳态每帧一次 259 KB memcpy 加 N 次精灵 blit。

### 鱼的运动（改这里之前先看）

- 速度 **20~24 px/s**，22 fps 下每帧走 0.9~1.1 px，位置取整后是连续漂移。
- 避让**只作用在期望速度上**（斥力叠加后归一化到 0.6~1.6×speed），绝不直接改 `x/y`：
  直接改坐标 = 每帧凭空瞬移，实测最狠时净位移只剩 0.1 px/帧、方向随机 ⇒ 鱼像钉在原地抖。
- 间距用**身体半径** `0.36*min(w,h)`（10~30 px），不能用精灵半宽——大鱼半宽 55 px 会让
  7 条鱼两两永久"重叠"，避让力互相抵消，鱼全被按住。
- 换巡游目标时沿当前朝向偏 ±70°（6 次里留 2 次全随机），避免"急停掉头"。

自证：串口发 `k`，看 `dx` 是否 ≈ `v × dt`，且 `hypot(dx,dy)/dt` 不低于 6 px/s。

### 姿态与素材（"跳帧"的另两个来源）

1. **姿态节奏锁到显示帧**：`f->pose` 每 **2 个显示帧**换一次（≈11 姿态/秒）。
   以前按时间连续推进，PIXEL 的 16 帧 ≈15 姿态/秒，与 22 fps 不整除（1.47），
   姿态被采样成 1,2,1,1,2 帧一拍 —— 画面就是"一跳一跳"。
2. **素材帧本身在"转身"**：chibi 循环末尾 1~3 帧是整条鱼**转向镜头**的正面视图
   （锦鲤 f13~f15）。混在侧视游泳循环里播，每 1.5 秒整条鱼跳一下（实测质心 5.3 px，
   而平移每帧只有 0.9 px）。`convert_assets.py` 的 `stabilize()` / `stabilize_pair()`：

   - 用**与多数票剪影的 IoU** 判姿态（侧视 >0.8，正面 ~0.36），只裁**末尾连续**那一段
     （中段低 IoU 的扑鳍帧必须保留，否则循环会断）；
   - 留下的帧按**质心中位数对齐**（补 4px 透明边，避免切鳍）；
   - 左向帧改用右向帧镜像重建，保证左右节奏一致。

   修后全部 chibi/esp 精灵的**帧间质心跳 ≤ 0.97 px、循环接缝 ≤ 0.82 px**。

### 选鱼规则

- **选中即出现**：打了勾的鱼种至少有一条在缸里，`COUNT` 不能小于种类数。
- 物种池在生成前**打乱**，关掉一个鱼种不会让后面每种都往前挪一位。
- 改参数走 `aqua_scene_apply()`：**就地**改物种/增删鱼，不整缸重生
  （整缸重生会让所有鱼瞬移到随机位置，每点一下格子整缸跳一次）。

## 素材管线

`tools/convert_assets.py` 把上游 `package/` 的美术烘焙成两个包：

| 源 | 处理 | 产物 |
|---|---|---|
| `chibi/q1..q8.pak` | AQF1 解码 → 1.5x → 姿态稳定 → 重新打包 | `sprites.bin` 里的 `chibi_*` |
| `espresso/f1..f13.pak` | 同上 | `esp_*` |
| `neon.pack`（226 帧） | 按 `neon.lua` 的 sprite-index 取帧 → 1.5x | `neon_*` |
| `line/j0..j15.bmp` | BMP565 → 1.5x | `line_jelly` |
| `aquarium.lua` 的字符画 | 用 Menlo 渲染到 12×18 字格 × 3 个浮动相位 | `line_*` |
| `chibi/qbed6.bmp` | 放大到 540×203 | `bed6` |
| `espresso/bg2..bg7.bmp` | 放大到 576×278 | `scene2..7` |
| （程序化） | 霓虹海草 / 珊瑚 / 海藻线稿 | `plant_*` |

两种包格式（小端）：

```
SAPK  "SAPK" u16 ver=1 u16 n
      n × { char name[20]; u16 w,h; u8 nframes; u8 total; u16 pad; u32 off }
      数据区：total 帧 × w×h × u16（RGB565，已按 LV_COLOR_16_SWAP 交换）

SBGP  "SBGP" u16 n
      n × { char name[20]; u16 w,h; u32 off }
      数据区：w×h × u16
```

- 帧序：前 `nframes` 帧朝右，其余是左向镜像；透明键 = `0x0000`。
- **字节序**：平台 `CONFIG_LV_COLOR_16_SWAP=y`，写盘前逐字 `bswap16`；
  C 侧程序化颜色统一走 `to_fb()`。

重新生成（需要 Pillow + numpy，源素材路径见脚本顶部 `SRC`）：

```bash
git clone --depth 1 --filter=blob:none --sparse https://github.com/clocteck/holocubic-apps
cd holocubic-apps && git sparse-checkout set CyberAquarium
python3 tools/convert_assets.py
```

## 已知限制

- 资源全量嵌在固件里（6.5 MB），首帧要解索引；后续可改成 SD / appdata 懒加载。
- 没有移植上游的**局域网网页选鱼**（选鱼改成了设备端面板：
  原版"选鱼"本质就是每种鱼一个 0/1 开关，面板语义一致）。
- 圆屏四角不可见，鱼的活动范围按椭圆约束（rx=152, ry=126）。
- PIXEL / REEF 的水草是现成美术图，`PLANTS` 只作用于 LINE / NEON。

## 许可

**GPL-3.0**（根目录 `LICENSE`）。上游 CyberAquarium 是 GPL-3.0，本工程是它的衍生作品，
因此整体以 GPL-3.0 分发：

| 部分 | 许可 |
|---|---|
| `main/apps/aqua_*`、`ui_aquarium.*`、`main/assets/*`、`tools/convert_assets.py` | **GPL-3.0-or-later** |
| `components/sdgoods_board/`、`platform/`、`tools/` 等平台代码（来自 SDGOODS-ESP32S3） | Apache-2.0（`LICENSE-APACHE-2.0.txt`） |
| `components/sdgoods_board/fonts/` | SIL OFL 1.1 |
| `main/patches/` | MIT（LVGL） |

素材出处：`FISH-CREDITS.txt`（含 Asciiquarium，GPL-2.0-or-later）、
`ESPRESSO-LICENSE.txt`（MIT）、`FONT-LICENSE.txt`（SIL OFL 1.1），汇总见 `NOTICE`。

> 只想用平台层做闭源产品 → 请回 [SDGOODS/SDGOODS-ESP32S3](https://github.com/SDGOODS/SDGOODS-ESP32S3)
> 取 Apache-2.0 原版。本仓库的平台代码仍是 Apache-2.0，但与 GPL-3.0 代码组合后，
> 组合作品整体受 GPL-3.0 约束。

## 致谢

- [clocteck/holocubic-apps](https://github.com/clocteck/holocubic-apps) — 玩法、行为与全部美术
- [Asciiquarium](https://github.com/cmatsuoka/asciiquarium) — ASCII 鱼字形（Kirk Baucom）
- [Aquarium_Espresso](https://github.com/mochimochi-man) — 写实水草缸美术
- [LVGL](https://lvgl.io/) 与 ESP-IDF
