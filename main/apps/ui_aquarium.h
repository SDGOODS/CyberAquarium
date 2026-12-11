/*
 * 赛博鱼缸（Cyber Aquarium）—— 谷仓次元屏移植版
 * https://github.com/SDGOODS/CyberAquarium
 *
 * Copyright (c) 2026 深圳希德创新网络有限公司 (SDGOODS)
 * 玩法与美术移植自 clocteck/holocubic-apps 的 CyberAquarium（GPL-3.0）
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

/*
 * 本工程唯一应用的入口（派生自 app_template）。
 * 开机直接进入本应用（见 apps_registry.c 的 home_create_show）。
 */

/* 进入 / 显示本应用（注册在 main/apps/apps_registry.c 的 s_apps[] 表里） */
void ui_aquarium_start(void);

/* 每帧推进（由 apps_registry.c 汇总后交给平台主循环；不在前台时立即返回） */
void ui_aquarium_poll(void);
