/*
 * 赛博鱼缸（Cyber Aquarium）—— 谷仓次元屏移植版
 * https://github.com/SDGOODS/CyberAquarium
 *
 * Copyright (c) 2026 深圳希德创新网络有限公司 (SDGOODS)
 * 玩法与美术移植自 clocteck/holocubic-apps 的 CyberAquarium（GPL-3.0）：
 *   https://github.com/clocteck/holocubic-apps
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * aqua_panel.h —— 选鱼面板（底部上滑呼出）
 *
 * 两页：
 *   FISH  鱼种网格，点一下开/关这条鱼
 *   SETUP 数量 / 水草 / 自动投喂
 * 改动即时生效并写入 NVS（每种画风一套）。
 */
#pragma once

#include <stdbool.h>

#include "lvgl.h"
#include "aqua_scene.h"

/* parent：应用屏；scene：当前场景；on_change：参数改了之后通知上层重画 */
void aqua_panel_init(lv_obj_t *parent, aqua_scene_t *scene, void (*on_change)(void));

void aqua_panel_open(void);
void aqua_panel_close(void);
bool aqua_panel_is_open(void);

/* 切换画风后调用：重新按新画风的物种表铺格子 */
void aqua_panel_rebuild(void);

/* 热区换算自证（串口 h）：固定样本，结果打进日志 */
void aqua_panel_hit_selftest(void);

/* 切到 FISH / SETUP 页（面板未打开时也会切，下次打开生效） */
void aqua_panel_show_setup(bool on);
