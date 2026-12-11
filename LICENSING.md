# 授权说明

本工程是**赛博鱼缸（Cyber Aquarium）**在**谷仓次元屏**（谷仓电子徽章）上的移植版。
设备名称、平台代码的著作权与相关权利归**深圳希德创新网络有限公司（SDGOODS）**所有；
玩法与美术来自上游 GPL-3.0 项目（见下文）。许可只授权著作权，
**不包含项目名、产品名与商标**（见 [TRADEMARK.md](TRADEMARK.md)）。

## 整体：GPL-3.0

上游 CyberAquarium 以 **GPL-3.0** 发布，本工程是它的衍生作品，
因此**本仓库整体以 GPL-3.0 分发**（根目录 [LICENSE](LICENSE) 为 GPL-3.0 全文）：

- 可自由使用、修改、再分发，**包括商用**；
- 分发（含分发二进制、转让烧好固件的设备）时**必须提供完整对应源码**，并保留版权与许可声明；
- 衍生作品**必须以 GPL-3.0 发布**，不能改为闭源许可。

## 一张表看清

| 部分 | 许可 | 说明 |
|---|---|---|
| `main/apps/aqua_*`、`main/apps/ui_aquarium.*` | **GPL-3.0-or-later** | 移植自上游的玩法与渲染 |
| `main/assets/sprites.bin`、`backdrops.bin` | **GPL-3.0-or-later** | 由上游美术重采样而来 |
| `tools/convert_assets.py`、`tools/aqua_shot.py` | **GPL-3.0-or-later** | 素材管线 / 抓屏工具 |
| `components/sdgoods_board/`（平台层） | Apache-2.0 | 见 [LICENSE-APACHE-2.0.txt](LICENSE-APACHE-2.0.txt) |
| `platform/`、`profiles/`、`docs/`、平台 `tools/`（脚本） | Apache-2.0 | 同上 |
| `main/patches/` | MIT | LVGL 原许可 |
| `components/sdgoods_board/fonts/` | SIL OFL 1.1 | 字体原许可 |
| 写实美术（`scene*`、`esp_*`） | MIT | Aquarium_Espresso，见 `ESPRESSO-LICENSE.txt` |
| ASCII 鱼字形（`line_*`） | GPL-2.0-or-later | Asciiquarium，见 `FISH-CREDITS.txt` |

> Apache-2.0 与 GPL-3.0 单向兼容：平台代码**本身仍是 Apache-2.0**，
> 但与 GPL-3.0 代码组合成同一件作品分发时，整个组合作品受 GPL-3.0 约束。
> 如果你只想用平台层做**闭源**产品，请回
> [SDGOODS/SDGOODS-ESP32S3](https://github.com/SDGOODS/SDGOODS-ESP32S3) 取 Apache-2.0 原版。

## 商标仍然是单独的

代码许可**不含商标许可**。你可以用代码做产品、做服务、卖钱，
但**不能**把 `SDGOODS` /「谷仓」用作你的产品名、公司名、店铺名或暗示官方背书。
具体规定见 [TRADEMARK.md](TRADEMARK.md)。

## 上游与素材

- [clocteck/holocubic-apps](https://github.com/clocteck/holocubic-apps) — CyberAquarium（GPL-3.0）
- [Asciiquarium](https://github.com/cmatsuoka/asciiquarium) — ASCII 鱼字形，
  Copyright (C) 2003 Kirk Baucom（GPL-2.0-or-later，见 `FISH-CREDITS.txt`）
- Aquarium_Espresso — 写实水草缸美术（MIT，见 `ESPRESSO-LICENSE.txt`）
- Cascadia Code — 字符画字体（SIL OFL 1.1，见 `FONT-LICENSE.txt`）

逐文件的归属与再许可说明汇总在 [NOTICE](NOTICE) 第四节。
