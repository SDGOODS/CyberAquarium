/*
 * 赛博鱼缸（Cyber Aquarium）—— 谷仓次元屏移植版
 * https://github.com/SDGOODS/CyberAquarium
 *
 * Copyright (c) 2026 深圳希德创新网络有限公司 (SDGOODS)
 * 玩法与美术移植自 clocteck/holocubic-apps 的 CyberAquarium（GPL-3.0）
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * aqua_fishing.h —— 钓鱼小游戏
 *
 * 上游是 HoloCubic 的 fishing.lua（366 行）：单键钓鱼，抛竿 → 等鱼咬 →
 * 限时提竿 → 鱼飞出水面 → 计数。本模块把状态机与绘制搬到 C，
 * 坐标按 360×360 圆屏重排（原版 320×240，竿柄在屏幕外）。
 *
 * 与上游的差异：
 *   · 钓到的鱼**会被从缸里移走**（和上游一致），30 秒后从屏幕左右某一侧
 *     游回来；上游是 15 秒，这里放宽到 30 秒（圆屏小缸，离开太久会显得空）
 *   · 用"最近格心"式的几何约束把竿/线/饵收进圆屏安全区
 *   · 不画竿的分段渐变，改成 3 段明暗（360 屏上 1px 色差看不出来）
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "aqua_scene.h"

typedef enum {
    AQUA_FISHING_OFF = 0,   /* 钓鱼关闭 */
    AQUA_FISHING_IDLE,      /* 竿在手，饵挂在钩上 */
    AQUA_FISHING_CAST,      /* 抛竿飞行中 */
    AQUA_FISHING_WAIT,      /* 饵在水里，等鱼来 */
    AQUA_FISHING_HOOKED,    /* 鱼咬住了，等玩家提竿（限时） */
    AQUA_FISHING_EMPTY,     /* 窗口过了，鱼跑了，饵还在 */
    AQUA_FISHING_REEL,      /* 收线 */
    AQUA_FISHING_LIFT,      /* 鱼被拉出水面 → 飞向顶部计数板，到板上后鱼离缸 */
} aqua_fishing_phase_t;

typedef struct {
    aqua_fishing_phase_t phase;
    uint8_t tier;          /* 1..3，0 视为 OFF */
    int     count;         /* 累计钓到几条 */

    float   t0;            /* 当前阶段起点（场景时间） */
    float   rod_len;       /* 本竿长度 */
    float   line_len;      /* 本竿主线长 */
    float   bx, by;        /* 饵（钩）的位置 */
    float   x0, y0;        /* 抛竿起点 / 收线起点 */
    float   from_x, from_y;/* 提竿起点（鱼出水点） */
    float   air_x, air_y;  /* 空中的鱼 */
    float   air_scale;
    float   swing;         /* 线的摆角（阻尼摆） */
    float   swing_v;

    int     lure;          /* 正在被饵吸引的鱼下标，-1 = 无 */
    int     last_lure;     /* 上次被吸引的鱼（给惩罚分，别盯着一条鱼钓） */
    int     hooked;        /* 咬住钩的鱼下标，-1 = 无 */
    float   visit_at;      /* 下次尝试吸引鱼的时刻 */
    float   give_up_at;    /* 这条鱼放弃的时刻 */
    float   window_end;    /* 提竿截止时刻 */
    float   nibble;        /* 鱼已经在饵边待了多久（防"一帧就咬"） */

    float   splash_t;      /* 水花起点，<0 表示没有 */
    float   splash_x;
    float   pulse_t;       /* 计数板闪光起点，<0 = 没有；钓上一条时点一下 */

    uint32_t rng;
} aqua_fishing_t;

/* 重置到 IDLE（tier=0 则 OFF）。 */
void aqua_fishing_init(aqua_fishing_t *g, aqua_scene_t *s, int tier);

/* 切换档位（0=关）。会取消当前这一竿。 */
void aqua_fishing_set_tier(aqua_fishing_t *g, aqua_scene_t *s, int tier);

/* 点一下（钓鱼模式下所有点按都走这里）：按当前阶段决定 抛竿 / 提竿 / 收线。 */
void aqua_fishing_press(aqua_fishing_t *g, aqua_scene_t *s);

/* 推进一帧。 */
void aqua_fishing_step(aqua_fishing_t *g, aqua_scene_t *s, float dt);

/* 画竿 / 线 / 饵 / 空中的鱼 / 计数，叠在场景之上。 */
void aqua_fishing_draw(const aqua_fishing_t *g, const aqua_scene_t *s, uint16_t *fb);

bool aqua_fishing_active(const aqua_fishing_t *g);

/* 阶段名（日志/自证用） */
const char *aqua_fishing_phase_name(aqua_fishing_phase_t p);

/* 当前档位的提竿窗口（秒），0 = 关 */
float aqua_fishing_window(int tier);
