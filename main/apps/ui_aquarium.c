/*
 * 赛博鱼缸（Cyber Aquarium）—— 谷仓次元屏移植版
 * https://github.com/SDGOODS/CyberAquarium
 *
 * Copyright (c) 2026 深圳希德创新网络有限公司 (SDGOODS)
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * 玩法与美术移植自 clocteck/holocubic-apps 的 CyberAquarium（GPL-3.0）：
 *   https://github.com/clocteck/holocubic-apps
 * 本文件中移植/改编自上游的部分按 GPL-3.0 使用；上游版权与素材授权
 * 见工程根 LICENSE 与 NOTICE。
 *
 * 交互：
 *   晃一下      → 钓鱼动作（抛竿 / 提竿 / 收线，按当前阶段）
 *   点按        → 在对应水平位置撒一把饵
 *   长按 0.7s   → 切换画风（线条 / 像素 / 写实 / 霓虹）
 *   上滑        → 呼出设置面板
 */

#include "ui_aquarium.h"

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdbool.h>

#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "sdgoods_board.h"
#include "sdgoods_hw_info.h"
#include "aqua_scene.h"
#include "aqua_panel.h"
#include "aqua_fishing.h"

LV_FONT_DECLARE(si_yuan_black_icon_16);

static const char *TAG = "aquarium";

#define FRAME_MS       33      /* 帧间隔下限（≠实际帧率）：整屏 flush 路径实测 ~29ms，
                                * 加绘制 16ms ⇒ 真实节奏 ~45ms/22fps，平台结构上限 */
#define LONG_PRESS_MS  700
#define TAP_MOVE_MAX   26      /* 圆屏边缘触摸会飘几像素，容差留大一点 */
/* 上滑呼面板：底部区起手最省力，所以阈值小、区域大；
 * 其它位置要一个明确的长上滑，避免和投喂点按/滑手混淆。
 * 阈值定得低是因为圆屏下沿的触摸在边缘附近会丢几帧（抬指前只采样到 20~30px）。 */
#define SWIPE_UP_ZONE  120     /* 底部多少像素内起手算「底部区」 */
#define SWIPE_UP_DY    28      /* 底部区内的上滑阈值 */
#define SWIPE_UP_ANY   64      /* 屏幕其它位置的上滑阈值 */

static lv_obj_t   *s_scr;
static lv_obj_t   *s_canvas;
static lv_obj_t   *s_toast;
static uint16_t   *s_fb;          /* 360x360 RGB565，PSRAM */
static aqua_scene_t s_scene;
static aqua_fishing_t s_fishing;
static bool        s_ready;

static int64_t     s_last_frame_us;
static int64_t     s_press_us;
static lv_point_t  s_press_pt;
static bool        s_pressed;
static bool        s_long_done;
static int64_t     s_toast_until_us;
static uint32_t    s_frames;
static int64_t     s_fps_us;
static volatile uint8_t s_req_next_style;
static volatile uint8_t s_req_feed;      /* 1=按下 2=松手 0=空闲 */
static volatile uint8_t s_req_cc;        /* 打开控制中心（验证浮层暂停） */
static volatile uint8_t s_req_panel;     /* 打开选鱼面板（触摸手势的调试替身） */
static volatile uint8_t s_req_setup;     /* 面板切到 SETUP 页 */
static volatile uint8_t s_req_test;      /* 轮换鱼数量（验证 参数→场景 链路） */
static volatile uint8_t s_req_probe;     /* 逐帧打印 0 号鱼位移 + 帧间隔（平滑度自证） */
static volatile uint8_t s_req_kind_off;  /* 取消选中缸里第一种鱼（模拟点格子关掉） */
static volatile uint8_t s_req_kind_all;  /* 全部物种重新选中 */
static volatile uint8_t s_req_panel_close; /* 关掉选鱼面板（截屏/调试用） */
static volatile uint8_t s_req_rod;         /* 钓竿动作（合成点按会飘，留个等效入口） */
static volatile uint8_t s_req_tier;        /* 钓鱼档位循环 0→1→2→3 */
static volatile uint8_t s_req_catch;       /* 直接钓走 0 号鱼（自证"移缸 + 30s 归队"） */
static volatile uint8_t s_req_wake;        /* 把等待归队的鱼立刻叫回来（跳过 30s 等待） */
static volatile uint8_t s_req_imu;         /* 逐帧打印 IMU 模长（晃动阈值标定） */
static float       s_dev_max;            /* 自上次探针以来见过的最猛一帧偏离（标定用） */
/* 现场标定统计（自上次探针以来）：连续超阈值的最长连击、峰值、帧间变化、触发次数 */
static int   s_st_run;
static int   s_st_maxrun;
static float s_st_peak_g;
static float s_st_jerk_g;
static int   s_st_trig;
static int   s_st_dev_frames;   /* 偏离超阈值的总帧数 */
static int   s_st_armed_frames; /* 其中 armed=1 的（应该能触发） */
static int   s_st_blocked_frames; /* 其中 armed=0 的（被不应期挡住） */
static int   s_st_low_frames;   /* 其中"手停住"（dev<0.12g）的帧数：恢复的燃料 */
static bool        s_paused;             /* 控制中心等系统浮层盖在上面 */
static bool        s_panel_was_open;
static int64_t     s_tap_us;             /* 上一次屏幕点按（松手）时刻，用于抑制晃动误触发 */

/* ------------------------------------------------------------------ 晃动检测
 * 平台层只暴露 sdgoods_hw_gyro()：它读的是 QMI8658 从 0x3B 起的 6 字节，
 * 也就是**加速度计** AX/AY/AZ（CTRL2=0x15 ⇒ 使能 + ±4g），驱动又按 64/32768 缩放。
 * 真机实测（2026-12-11 静止平放）：模长 30.0~31.1、噪声 <0.5 ⇒ **1g ≈ 31 单位**。
 *
 * 判据只用「模长偏离基线」，不看单轴：把设备转个方向时重力只是换到另一个轴，
 * 模长不变 ⇒ 单纯转动/倾斜不会误触发；真正"晃"才会改变模长。
 * 单击屏幕的冲击只有 1~2 帧（采样 ~22Hz），窗口内要累计 3 帧才算晃 ⇒ 点按不误触。
 */
/* 阈值都按「基线的比例」算，不写死单位：同一个 1g，实测模长会在 27~31 之间随
 * 摆放姿态/轴灵敏度变化（真机两种姿态分别读到 31 和 27），用比例才不会换个方向就变钝。
 *
 * ⚠️ 采样只有 ~22Hz（跟渲染帧同步），一次"甩"常常只有 2~4 个采样点 —— 所以判据是
 * 「连续两帧超过 0.32g」或「单帧就超过 1g（很狠的一甩）」，不再要求"3 帧"：
 * 3 帧 ≈150ms，短促的甩腕根本凑不满，实测会出现"甩了没反应"。
 * 防误触靠的是**连续**（两次独立点按中间必然有落回，凑不出连续两帧）和停稳再武装。 */
#define SHAKE_DEV_G    0.40f    /* 单帧偏离 ≥0.40g 才算"在晃"（抬手/走路够不到） */
#define SHAKE_PEAK_G   0.70f    /* 连续两帧时，峰值至少 ≥0.70g（轻碰/微动够不到） */
#define SHAKE_SINGLE_G 1.30f    /* 单帧偏离 ≥1.30g（很狠的一下）直接算一次 */
#define SHAKE_JERK_G   0.40f    /* 相邻两帧模长变化 ≥0.40g：真"甩"才有，慢慢转方向没有 */
#define SHAKE_CONSEQ   2        /* 连续超阈值帧数 */
#define SHAKE_WINDOW   0.35f    /* 峰值窗口（秒） */
#define SHAKE_LOW_G    0.12f    /* "手停住了"：偏离回落到 0.12g 以内 */
#define SHAKE_LOW_FRAMES 3      /* 连续这么多帧很安静 ⇒ 允许下一次（≈0.135s，比半个振动周期长） */
#define SHAKE_REARM_MAX 1.50f   /* 兜底：触发后最多这么久一定恢复（绝不永久卡死） */
#define SHAKE_WARMUP   0.50f    /* 启动/恢复后先用这段时间把基线拉正（拿在手上开机也不会误判） */
#define SHAKE_AFTER_TAP 0.30f   /* 刚点过屏幕的这段时间内不判晃动（防"点一下=喂食+钓鱼"） */

typedef struct {
    float   base;   /* 重力模长 = |重力向量 EMA|（慢跟踪） */
    float   gx, gy, gz; /* 重力向量 EMA：**矢量**低通才能把晃动平均掉，
                         * 直接对模长做 EMA 会被晃动的峰值抬高（1g 均值 > 1g） */
    float   win;    /* 当前峰值窗口已累计时长 */
    float   peak;   /* 窗口内最大偏离 */
    float   prev_m; /* 上一帧模长（算 jerk 用） */
    float   jerk;   /* 窗口内最大帧间变化 */
    float   rearm;  /* 触发后的不应期剩余（到点强制恢复，兜底用） */
    float   warm;   /* 基线预热已用时长 */
    float   last_peak; /* 上一次触发的峰值偏离（日志用，便于现场标定） */
    uint8_t consec; /* 当前连续超阈值帧数 */
    uint8_t lowrun; /* 连续"很安静"的帧数（手停住了） */
    uint8_t init;   /* 已收到第一帧 */
    uint8_t armed;  /* 1 = 允许触发 */
} shake_t;

static shake_t s_shake;

/* 纯函数：喂一帧加速度，返回 true = 判定为"用力晃了一下"。
 * 抽成纯函数是为了能用固定样本自证（串口 w），不依赖真的去摇设备。
 *
 * 关键有两条：
 *   ① 一次**连续**晃动只出一次 true：触发后要"距离上一个强样本 ≥0.3s"才重新武装，
 *      否则一下挥动持续 1s 会在中途又触发一次（刚抛竿就自己收杆）。
 *   ② 重力基线必须用**矢量**低通：晃动的模长永远为正，按模长做 EMA 会被抬高
 *      （实测一次狠甩能把基线从 31 抬到 45），抬高后"停稳"永远不成立 ⇒
 *      **第一次有反应、后面怎么甩都没反应**。矢量低通时往复分量互相抵消，基线不漂。 */
static bool shake_update(shake_t *k, float x, float y, float z, float dt)
{
    const float m = sqrtf(x * x + y * y + z * z);

    if (!k->init) {                 /* 第一帧只立基线 */
        k->init = 1;
        k->gx = x;
        k->gy = y;
        k->gz = z;
        k->base = m;
        k->prev_m = m;
        k->warm = 0.0f;
        k->armed = 0;
        return false;
    }
    if (k->warm < SHAKE_WARMUP) {   /* 预热：基线快速收敛，这段时间不判定 */
        k->warm += dt;
        k->gx += (x - k->gx) * 0.35f;
        k->gy += (y - k->gy) * 0.35f;
        k->gz += (z - k->gz) * 0.35f;
        k->base = sqrtf(k->gx * k->gx + k->gy * k->gy + k->gz * k->gz);
        if (k->warm >= SHAKE_WARMUP) {
            k->armed = 1;
        }
        return false;
    }

    /* 重力向量低通（τ≈2s）：转方向跟得上，晃动的往复被平均掉 ⇒ 基线不会被抬高 */
    k->gx += (x - k->gx) * 0.02f;
    k->gy += (y - k->gy) * 0.02f;
    k->gz += (z - k->gz) * 0.02f;
    k->base = sqrtf(k->gx * k->gx + k->gy * k->gy + k->gz * k->gz);

    const float g = (k->base > 10.0f) ? k->base : 31.0f;
    const float dev = fabsf(m - g);
    const float jerk = fabsf(m - k->prev_m);   /* 帧间变化：真"甩"才有，转方向是渐变的 */
    k->prev_m = m;
    const bool strong = (dev >= SHAKE_DEV_G * g);

    /* 峰值 / 帧间变化：窗口内每帧都记（弱帧也可能是峰值回落的那一侧） */
    k->win += dt;
    if (k->win > SHAKE_WINDOW) {
        k->win = dt;
        k->peak = 0.0f;
        k->jerk = 0.0f;
    }
    if (dev > k->peak) {
        k->peak = dev;
    }
    if (jerk > k->jerk) {
        k->jerk = jerk;
    }

    if (k->rearm > 0.0f) {
        k->rearm -= dt;
    }
    /* "手停住了"：偏离几乎回到 0。一次挥动过零点只有 ~10ms，但 22Hz 采样正巧可能连采
     * 两帧零点（一个半周期 ≈100ms 只有 2 个点）⇒ 要求 **3 帧**（135ms > 半周期）才算停手。 */
    const bool calm = (dev < SHAKE_LOW_G * g);
    k->lowrun = calm ? (uint8_t)((k->lowrun < 255) ? (k->lowrun + 1) : 255) : 0;

    if (strong) {
        k->consec = (k->consec < 255) ? (uint8_t)(k->consec + 1) : 255;
    } else {
        k->consec = 0;
    }

    if (!k->armed) {
        /* 恢复的两条路（任一成立即可）：
         *   ① 连续 3 帧"手停住了"（≈0.135s，比一次振动的半个周期长）—— 甩完自然会有；
         *   ② 不应期到点强制恢复 —— 兜底，保证"再甩一定能再动"。
         * ⚠️ 之前只有一条「连续 0.3s 偏离 <0.32g」，真机实测（imu stats maxrun=55、
         *     armed=9 帧）甩动之间根本攒不满 0.3s，于是第一次之后就永久哑掉： */
        if (k->lowrun >= SHAKE_LOW_FRAMES || k->rearm <= 0.0f) {
            k->armed = 1;
            k->win = 0.0f;
            k->consec = 0;
            k->peak = 0.0f;
            k->jerk = 0.0f;
            k->lowrun = 0;
        }
        return false;
    }

    /* 三条门槛同时成立才算"甩"：
     *   ① 连续两帧偏离够大（或单帧特别狠）；
     *   ② 峰值够大；
     *   ③ **帧间变化够剧烈** —— 慢慢把设备转个方向时 |a| 也会变（轴灵敏度误差），
     *      但每帧只变一点点，靠这一条把它们挡在外面。 */
    const bool sharp    = (k->jerk >= SHAKE_JERK_G * g);
    const bool repeated = (k->consec >= SHAKE_CONSEQ) && (k->peak >= SHAKE_PEAK_G * g);
    const bool single   = (k->consec >= 1) && (k->peak >= SHAKE_SINGLE_G * g);
    if (sharp && (repeated || single)) {
        k->last_peak = k->peak / g;
        k->armed = 0;
        k->rearm = SHAKE_REARM_MAX;
        k->lowrun = 0;
        k->win = 0.0f;
        k->consec = 0;
        k->peak = 0.0f;
        k->jerk = 0.0f;
        return true;
    }
    return false;
}

/* 自证样本生成：按帧号给出加速度（dt=0.045 ⇒ 前 12 帧 = 基线预热期）。
 * 标尺按真机实测取：静止模长 31（1g）、用力晃 = 58→6 交替（±0.8~0.87g）、
 * 点按冲击 = 单帧 58；倾斜 = 重力在 x/z 之间轮转、**模长恒为 31**（证明"转设备不触发"）。
 * "轻碰一下"= 单帧 50（≈0.6g 偏离，够不到 1g 的单帧阈值）；"狠甩一下"= 单帧 65（≈1.1g）。
 * 采样 ~22Hz，一次短促甩腕只有 2~3 个点 —— 样本也按这个密度给。 */
enum { SH_REST, SH_TILT, SH_QUICK_FLIP, SH_TAP, SH_NUDGE, SH_LIGHT_MOVE, SH_FLICK,
       SH_DOUBLE_TAP, SH_SHAKE, SH_HARD_SHAKE, SH_LONG_SHAKE, SH_PAUSE_SHAKE,
       SH_QUICK_TWICE, SH_SHORT_GAP, SH_BOOT_MOVING };

static void shake_sample(int mode, int f, float *x, float *y, float *z)
{
    static const float wob[] = { 31, 58, 6, 58, 6, 58, 6, 58, 6, 31 };
    static const float hard[] = { 31, 151, -89, 151, -89, 151, -89, 151, -89, 31 };
    *x = 0.0f;
    *y = 0.0f;
    *z = 31.0f;
    switch (mode) {
    case SH_TILT: {
        const float a = (float)f * 0.15f;
        *x = 31.0f * sinf(a);
        *z = 31.0f * cosf(a);
        break;
    }
    case SH_QUICK_FLIP:                             /* 0.3s 内把设备转个方向：模长渐变 31→20 */
        *z = (f >= 14 && f < 21) ? (31.0f - 1.6f * (float)(f - 14)) : (f >= 21 ? 20.0f : 31.0f);
        break;
    case SH_TAP:
        *z = (f == 14) ? 58.0f : 31.0f;
        break;
    case SH_NUDGE:                                  /* 轻碰一下：单帧 50（0.61g，不够两帧也不够狠） */
        *z = (f == 14) ? 50.0f : 31.0f;
        break;
    case SH_LIGHT_MOVE:
        /* "轻轻动一下"：连续 4 帧 0.61g —— 有持续、但不猛。抬手腕/挪设备就是这种，
         * 必须挡住（否则用户会觉得稍微一动就下杆）。 */
        *z = (f >= 14 && f < 18) ? 50.0f : 31.0f;
        break;
    case SH_FLICK:                                  /* 狠甩一下：单帧 75（1.42g，单帧就触发） */
        *z = (f == 14) ? 75.0f : 31.0f;
        break;
    case SH_DOUBLE_TAP:
        *z = (f == 14 || f == 21) ? 58.0f : 31.0f;   /* 间隔 0.3s，同一窗口内 2 帧 */
        break;
    case SH_SHAKE:
        *z = (f >= 14 && f < 34) ? wob[(f - 14) % 10] : 31.0f;   /* 连晃 0.9s */
        break;
    case SH_HARD_SHAKE:
        /* 真实甩动 = 重力 ±A（对称，z 会变负）：|a| = 151/89，模长均值被抬到 ~120。
         * 按"模长"做基线会被带偏，按"矢量"做不会 —— 这就是 1.2.3 "第一次有反应、
         * 后面没反应"的根因，用这条样本 + 基线漂移检查钉住。 */
        *z = ((f >= 14 && f < 24) || (f >= 44 && f < 54)) ? hard[f % 10] : 31.0f;
        break;
    case SH_LONG_SHAKE:
        *z = (f >= 14 && f < 44) ? wob[(f - 14) % 10] : 31.0f;   /* 连晃 1.35s */
        break;
    case SH_PAUSE_SHAKE:
        *z = ((f >= 14 && f < 24) || (f >= 44 && f < 54)) ? wob[(f % 10)] : 31.0f;
        break;
    case SH_QUICK_TWICE:
        /* 甩一下（0.45s）→ 手停 0.18s → 再甩一下。这就是用户实际的操作节奏：
         * 必须两次都认。旧实现要求"停稳 0.3s"才恢复 ⇒ 这里只认一次（阴控）。 */
        *z = ((f >= 14 && f < 24) || (f >= 28 && f < 38)) ? wob[f % 10] : 31.0f;
        break;
    case SH_SHORT_GAP:
        /* 中间只有 1 帧回落：这是挥动自身的过零点，不是"停手"，不能算新的一甩 */
        *z = ((f >= 14 && f < 24) || (f >= 25 && f < 35)) ? wob[f % 10] : 31.0f;
        break;
    case SH_BOOT_MOVING:
        *z = (f < 2) ? 58.0f : 31.0f;                /* 开机瞬间设备正在动 */
        break;
    default:
        break;
    }
}

/* 自证：固定样本 + 期望值手写（不从 shake_update 反推）。串口发 w 跑一遍。 */
static void shake_selftest(void)
{
    const float dt = 0.045f;                     /* ≈22fps 的实际帧间隔 */
    static const struct {
        int mode;
        int frames;
        int want;
        const char *what;
    } cases[] = {
        { SH_REST,         60, 0, "静止 2.7s" },
        { SH_TILT,         60, 0, "转动设备（模长恒定）" },
        { SH_QUICK_FLIP,   60, 0, "快速转方向（模长渐变、无冲击）" },
        { SH_NUDGE,        60, 0, "轻碰一下（单帧 0.61g）" },
        { SH_LIGHT_MOVE,   60, 0, "轻轻动一下（连续 4 帧 0.61g）" },
        { SH_FLICK,        60, 1, "狠甩一下（单帧 1.42g）→ 触发" },
        { SH_TAP,          60, 0, "点一下屏幕（1 帧 0.87g）" },
        { SH_DOUBLE_TAP,   60, 0, "0.3s 内点两下" },
        { SH_SHAKE,        60, 1, "用力晃一下（0.9s）→ 只出一次" },
        { SH_HARD_SHAKE,   70, 2, "狠甩两次（间隔 1.35s）→ 两次" },
        { SH_LONG_SHAKE,   70, 1, "一直晃 1.35s → 仍只出一次" },
        { SH_PAUSE_SHAKE,  70, 2, "晃→停稳→再晃 = 两次" },
        { SH_QUICK_TWICE,  60, 2, "甩→停 0.18s→再甩 = 两次" },
        { SH_SHORT_GAP,    60, 1, "中间只回落 1 帧（过零点）= 一次" },
        { SH_BOOT_MOVING,  60, 0, "开机瞬间设备在动（预热期不判定）" },
    };
    int pass = 0;
    const int total = (int)(sizeof(cases) / sizeof(cases[0]));
    for (int i = 0; i < total; i++) {
        shake_t k;
        memset(&k, 0, sizeof(k));
        int trig = 0;
        for (int f = 0; f < cases[i].frames; f++) {
            float x, y, z;
            shake_sample(cases[i].mode, f, &x, &y, &z);
            if (shake_update(&k, x, y, z, dt)) {
                trig++;
            }
        }
        if (trig == cases[i].want) {
            pass++;
        } else {
            ESP_LOGW(TAG, "shake case %d FAIL (%s): got %d want %d", i, cases[i].what,
                     trig, cases[i].want);
        }
    }
    /* 最后的机制检查：一次狠甩之后，重力基线必须回到 1g 附近。
     * 按"模长"做 EMA 的旧实现会漂到 60+，于是"停稳"永远不成立 ⇒ 第二次再也甩不动。 */
    {
        shake_t k;
        memset(&k, 0, sizeof(k));
        for (int f = 0; f < 70; f++) {
            float x, y, z;
            shake_sample(SH_HARD_SHAKE, f, &x, &y, &z);
            (void)shake_update(&k, x, y, z, dt);
        }
        const float drift = fabsf(k.base - 31.0f) / 31.0f;
        const bool ok = (drift <= 0.10f);
        ESP_LOGI(TAG, "shake case 13 %s (base drift %s%.0f%%)", ok ? "ok" : "FAIL",
                 ok ? "" : ">", drift * 100.0f);
        if (ok) {
            pass++;
        }
    }

    ESP_LOGI(TAG, "shake selftest %d/%d", pass, total + 1);
}

static void swipe_selftest(void);        /* 定义在 handle_touch 之前，串口 'g' 先用 */

/* ------------------------------------------------------------------ 串口调试
 * 覆盖平台的弱符号：
 *   'n' = 切下一种画风
 *   'f' = 在画面中央合成一次点按（验证投喂链路）
 * 触摸长按也能切画风，但截屏脚本没法"长按"，这两条命令让四种画风和投喂都能离屏核验。
 * 回调只置标志，真正的动作在 poll（LVGL 线程）里做。
 */
void sdgoods_console_ext_cmd(char c)
{
    if (c == 'n' || c == 'N') {
        s_req_next_style = 1;
    } else if (c == 'f' || c == 'F') {
        s_req_feed = 1;
    } else if (c == 'c' || c == 'C') {
        s_req_cc = 1;
    } else if (c == 'p' || c == 'P') {
        s_req_panel = 1;
    } else if (c == 'o' || c == 'O') {
        s_req_setup = 1;
    } else if (c == 't' || c == 'T') {
        s_req_test = 1;
    } else if (c == 'k' || c == 'K') {
        s_req_probe = 60;      /* 连续打印 60 帧后自停 */
    } else if (c == 'y' || c == 'Y') {
        s_req_kind_off = 1;
    } else if (c == 'u' || c == 'U') {
        s_req_kind_all = 1;
    } else if (c == 'g' || c == 'G') {
        swipe_selftest();      /* 纯函数自证，不碰 LVGL，直接在 console 任务里跑 */
    } else if (c == 'h' || c == 'H') {
        aqua_panel_hit_selftest();   /* 网格热区换算 + 三块热区边界 */
    } else if (c == 'j' || c == 'J') {
        s_req_rod = 1;
    } else if (c == 'd' || c == 'D') {
        s_req_tier = 1;
    } else if (c == 'b' || c == 'B') {
        s_req_catch = 1;       /* 自证：立刻钓走 0 号鱼（不用等鱼咬钩） */
    } else if (c == 'v' || c == 'V') {
        s_req_wake = 1;        /* 自证：把归队倒计时清零，立刻验证游回来 */
    } else if (c == 'w' || c == 'W') {
        shake_selftest();      /* 晃动判定自证（纯函数，固定样本 7 条） */
    } else if (c == 'i' || c == 'I') {
        s_req_imu = 90;        /* 连打 90 帧 IMU（标定晃动阈值用） */
    } else if (c == 'q' || c == 'Q') {
        s_req_panel_close = 1;       /* 关面板：真实点击还没法合成，留个等效入口 */
    }
}
/* ------------------------------------------------------------------ 工具 */

static void show_toast(const char *text, int ms)
{
    if (!s_toast) {
        return;
    }
    lv_label_set_text(s_toast, text);
    lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_toast, LV_ALIGN_TOP_MID, 0, 42);
    s_toast_until_us = esp_timer_get_time() + (int64_t)ms * 1000;
}

static void enter_style(aqua_style_t st)
{
    if (!aqua_scene_init(&s_scene, st)) {
        show_toast("ASSET ERR", 4000);
        return;
    }
    aqua_fishing_init(&s_fishing, &s_scene, s_scene.params.fishing);
    aqua_panel_rebuild();     /* 面板按新画风的物种表重铺 */
    show_toast(aqua_style_name_en(st), 1400);
    ESP_LOGI(TAG, "style -> %s", aqua_style_name_en(st));
}

/* 面板改了参数：立即生效（重排鱼群 + 重画背景） */
static void on_params_changed(void)
{
    /* 面板打开时钓鱼是冻结的，可能正有鱼被钓着。apply() 会就地重排鱼群，
     * 直接带着 hooked 下标过去会指到别的鱼（那条鱼的 in_hand 也会留在原地），
     * 所以先收竿再改参数。 */
    if (s_fishing.hooked >= 0) {
        aqua_fishing_set_tier(&s_fishing, &s_scene, s_fishing.tier);
    }
    aqua_scene_apply(&s_scene);
    if ((int)s_fishing.tier != (int)s_scene.params.fishing) {
        aqua_fishing_set_tier(&s_fishing, &s_scene, s_scene.params.fishing);
    }
}

/* ------------------------------------------------------------------ 手势 */

/* 上滑判定的纯函数：不读触摸、不碰 LVGL，便于用固定样本自证（串口 g）。
 * 规则：
 *   ① 必须向上（dy < 0），且竖向分量大于横向 —— 底部区左右抖一下不该开面板；
 *   ② 起点在底部 SWIPE_UP_ZONE 内 → 只要 28px；
 *   ③ 其它位置要 64px（明确的长上滑）。 */
static bool swipe_up_hit(int x0, int y0, int x, int y)
{
    const int dx = x - x0;
    const int dy = y - y0;
    if (dy >= 0 || -dy <= (dx < 0 ? -dx : dx)) {
        return false;
    }
    const int need = (y0 > AQUA_H - SWIPE_UP_ZONE) ? SWIPE_UP_DY : SWIPE_UP_ANY;
    return dy <= -need;
}

/* 自证：样本的期望值按上面三条规则手写，不从 swipe_up_hit 反推。
 * 串口发 g 跑一遍，任何一条不符就 print_mismatch 并计数。 */
static void swipe_selftest(void)
{
    static const struct {
        int x0, y0, x, y;
        int want;
        const char *what;
    } cases[] = {
        { 180, 300, 180, 272, 1, "bottom 28px up" },
        { 180, 300, 180, 270, 1, "bottom 30px up" },
        { 180, 300, 150, 292, 0, "bottom 8px up-left" },
        { 180, 300, 240, 270, 0, "bottom 30 up but 60 sideways" },
        { 180, 300, 180, 320, 0, "bottom swipes down" },
        { 180, 300, 180, 300, 0, "bottom tap" },
        { 180, 180, 180, 130, 0, "middle 50px up (below 64)" },
        { 180, 180, 180, 100, 1, "middle 80px up" },
        /* 底部区是 y > 240；从 230 起手已经出了区，同样的 30px 就不该算数 */
        { 120, 230, 120, 200, 0, "just above zone, 30px up" },
        { 120, 250, 120, 222, 1, "first row inside zone, 28px up" },
        { 300, 330, 280, 300, 1, "bottom-right edge 30px up" },
    };
    int pass = 0;
    const int total = (int)(sizeof(cases) / sizeof(cases[0]));
    for (int i = 0; i < total; i++) {
        const int got = swipe_up_hit(cases[i].x0, cases[i].y0, cases[i].x, cases[i].y) ? 1 : 0;
        if (got == cases[i].want) {
            pass++;
        } else {
            ESP_LOGW(TAG, "swipe case %d FAIL (%s): got %d want %d", i, cases[i].what,
                     got, cases[i].want);
        }
    }
    ESP_LOGI(TAG, "swipe selftest %d/%d", pass, total);
}

/* 晃一下 = 钓鱼键：按当前阶段抛竿 / 提竿 / 收线（上游本来就是"单键"语义） */
static void on_shake(void)
{
    if (!aqua_fishing_active(&s_fishing)) {
        ESP_LOGI(TAG, "shake ignored (fishing off)");
        return;
    }
    s_st_trig++;
    aqua_fishing_press(&s_fishing, &s_scene);
    ESP_LOGI(TAG, "shake -> %s (peak %.2fg)", aqua_fishing_phase_name(s_fishing.phase),
             s_shake.last_peak);
}

static void handle_touch(int64_t now_us)
{
    lv_indev_state_t st = sdgoods_touch_get_state();
    lv_point_t p = { 0, 0 };
    sdgoods_touch_get_point(&p);

    if (st == LV_INDEV_STATE_PRESSED) {
        if (!s_pressed) {
            s_pressed = true;
            s_press_us = now_us;
            s_press_pt = p;
            s_long_done = false;
        } else if (!s_long_done) {
            int dx = p.x - s_press_pt.x;
            int dy = p.y - s_press_pt.y;
            if (swipe_up_hit(s_press_pt.x, s_press_pt.y, p.x, p.y)) {
                /* 上滑：呼出选鱼面板（平台把底部这一划留给“关菜单”，单应用里没菜单可关） */
                s_long_done = true;
                aqua_panel_open();
                ESP_LOGI(TAG, "swipe up (%d,%d)->(%d,%d)", (int)s_press_pt.x,
                         (int)s_press_pt.y, (int)p.x, (int)p.y);
            } else if (dx * dx + dy * dy > TAP_MOVE_MAX * TAP_MOVE_MAX) {
                /* 移动了就不算长按（避免滑动时误切画风） */
                s_long_done = true;
            } else if (now_us - s_press_us >= LONG_PRESS_MS * 1000LL) {
                s_long_done = true;
                aqua_style_t next = (aqua_style_t)(((int)s_scene.style + 1) % AQUA_STYLES);
                enter_style(next);
            }
        }
    } else if (s_pressed) {
        s_pressed = false;
        if (!s_long_done && now_us - s_press_us < LONG_PRESS_MS * 1000LL) {
            /* 快速上滑：22fps 采样可能只在最后一帧抓到不足阈值的位移，
             * 所以松手时用「起点 → 松手点」再判一次，否则快滑会被当成投喂。 */
            if (swipe_up_hit(s_press_pt.x, s_press_pt.y, p.x, p.y)) {
                aqua_panel_open();
                ESP_LOGI(TAG, "swipe up@release (%d,%d)->(%d,%d) %dms",
                         (int)s_press_pt.x, (int)s_press_pt.y, (int)p.x, (int)p.y,
                         (int)((now_us - s_press_us) / 1000));
            } else {
                /* 点一下 = 喂鱼（钓鱼开着也照样喂：钓鱼改用"晃一下"触发） */
                s_tap_us = now_us;
                int n = aqua_scene_feed(&s_scene, s_press_pt.x, s_press_pt.y);
                ESP_LOGI(TAG, "feed (%d,%d) -> %d", (int)s_press_pt.x, (int)s_press_pt.y, n);
            }
        }
    }
}

/* ------------------------------------------------------------------ 生命周期 */

/* 控制中心打开时暂停：不止是省 CPU —— 浮层上的点按同样会进触摸缓存，
 * 不暂停的话用户在控制中心里点音量键，鱼缸会跟着撒一把饵。 */
static void on_pause(void)
{
    s_paused = true;
}

static void on_resume(void)
{
    s_paused = false;
    s_pressed = false;                              /* 按住状态下被盖住，松手事件可能丢了 */
    memset(&s_shake, 0, sizeof(s_shake));           /* 暂停期间没采样，基线/冷却都作废重来 */
    s_tap_us = 0;
    s_last_frame_us = esp_timer_get_time();         /* 别让恢复后的第一帧 dt 跳几十秒 */
    s_fps_us = s_last_frame_us;
    s_frames = 0;
}

static void on_menu_exit(void)
{
    s_scr = NULL;
    ESP_LOGI(TAG, "exit");
}

void ui_aquarium_start(void)
{
    if (s_scr) {
        lv_scr_load(s_scr);
        return;
    }

    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    if (!s_fb) {
        s_fb = heap_caps_malloc((size_t)AQUA_PIXELS * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_fb) {
            s_fb = heap_caps_malloc((size_t)AQUA_PIXELS * 2, MALLOC_CAP_8BIT);
        }
    }
    if (!s_fb) {
        lv_obj_t *lbl = lv_label_create(s_scr);
        lv_label_set_text(lbl, "NO PSRAM");
        lv_obj_center(lbl);
        lv_scr_load(s_scr);
        ESP_LOGE(TAG, "画布分配失败");
        return;
    }
    /* 首帧前先铺黑，避免 canvas 首次绘制读到随机内存 */
    memset(s_fb, 0, (size_t)AQUA_PIXELS * 2);

    s_canvas = lv_canvas_create(s_scr);
    lv_canvas_set_buffer(s_canvas, s_fb, AQUA_W, AQUA_H, LV_IMG_CF_TRUE_COLOR);
    lv_obj_set_pos(s_canvas, 0, 0);
    lv_obj_clear_flag(s_canvas, LV_OBJ_FLAG_SCROLLABLE);

    s_toast = lv_label_create(s_scr);
    lv_label_set_text(s_toast, "");
    lv_obj_set_style_text_font(s_toast, &si_yuan_black_icon_16, 0);
    lv_obj_set_style_text_color(s_toast, lv_color_white(), 0);
    lv_obj_set_style_text_letter_space(s_toast, 1, 0);
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);

    lv_scr_load(s_scr);

    /* 先挂 shell 再初始化场景：解包 6MB 资源要几十毫秒，
     * 期间屏上已经是本应用的黑底，不会闪到别的页面 */
    sdgoods_app_shell_bind(s_scr);
    sdgoods_app_shell_set_exit_cb(on_menu_exit);
    sdgoods_app_shell_set_pause_cb(on_pause);
    sdgoods_app_shell_set_resume_cb(on_resume);

    s_ready = aqua_scene_init(&s_scene, AQUA_NEON);
    if (!s_ready) {
        show_toast("ASSET ERR", 5000);
    }

    /* 面板最后建：保证它压在 canvas 之上 */
    aqua_fishing_init(&s_fishing, &s_scene, s_scene.params.fishing);
    aqua_panel_init(s_scr, &s_scene, on_params_changed);

    s_last_frame_us = esp_timer_get_time();
    s_fps_us = s_last_frame_us;
    ESP_LOGI(TAG, "start, ready=%d", (int)s_ready);
}

void ui_aquarium_poll(void)
{
    if (!s_scr || !s_fb) {
        return;
    }
    if (s_paused) {
        return;   /* 控制中心盖着：不读触摸、不推进、不推屏 */
    }
    if (s_req_panel) {
        s_req_panel = 0;
        aqua_panel_open();
    }
    if (s_req_panel_close) {
        s_req_panel_close = 0;
        aqua_panel_close();
    }
    if (s_req_tier) {
        s_req_tier = 0;
        int t = (int)s_scene.params.fishing + 1;
        if (t > 3) {
            t = 0;
        }
        s_scene.params.fishing = (uint8_t)t;
        aqua_params_save(s_scene.style, &s_scene.params);
        aqua_fishing_set_tier(&s_fishing, &s_scene, t);
        aqua_panel_rebuild();
        ESP_LOGI(TAG, "fishing tier -> %d", t);
    }
    if (s_req_rod) {
        s_req_rod = 0;
        aqua_fishing_press(&s_fishing, &s_scene);
    }
    if (s_req_setup) {
        s_req_setup = 0;
        aqua_panel_open();             /* open 会先落到 FISH 页 */
        aqua_panel_show_setup(true);   /* 再切到 SETUP */
    }
    if (s_req_test) {
        s_req_test = 0;
        /* 条数下限 = 选中的种类数（和面板、场景同一规则），在 [floor, AQUA_MAX_FISH] 里循环 */
        const int kn = aqua_style_kind_count(s_scene.style);
        int floor = 0;
        for (int i = 0; i < kn; i++) {
            floor += s_scene.params.on[i] ? 1 : 0;
        }
        if (floor < 1) {
            floor = 1;
        }
        int c = s_scene.params.count + 1;
        if (c > AQUA_MAX_FISH || c < floor) {
            c = floor;
        }
        s_scene.params.count = (uint8_t)c;
        aqua_scene_apply(&s_scene);
        aqua_params_save(s_scene.style, &s_scene.params);
        aqua_panel_rebuild();
        ESP_LOGI(TAG, "test: count=%d floor=%d", s_scene.params.count, floor);
    }
    if (aqua_panel_is_open()) {
        /* 面板是纯 LVGL 界面，触摸交给它；这里只把时间基准跟上，
         * 免得关面板后第一帧 dt 跳一大截、鱼瞬移 */
        s_panel_was_open = true;
        s_last_frame_us = esp_timer_get_time();
        return;
    }
    if (s_panel_was_open) {
        /* 刚关面板：点 X 的那一下还留在触摸缓存里，清掉，别让它变成一次投喂 */
        s_panel_was_open = false;
        s_pressed = false;
        s_last_frame_us = esp_timer_get_time();
    }

    const int64_t now = esp_timer_get_time();
    handle_touch(now);

    if (s_req_next_style) {
        s_req_next_style = 0;
        enter_style((aqua_style_t)(((int)s_scene.style + 1) % AQUA_STYLES));
    }
    if (s_req_cc) {
        s_req_cc = 0;
        sdgoods_cc_open();      /* 平台会回调 on_pause，pid 循环随之停住 */
    }
    /* 串口 'f'：直接调场景投喂。
     * 不走 sdgoods_touch_synth_report —— 真实触摸驱动每 ~10ms 会把轮询缓存
     * 写回真实坐标，合成点会被覆盖掉（实测记录的落点是上一次真实触摸）。 */
    if (s_req_feed) {
        s_req_feed = 0;
        ESP_LOGI(TAG, "feed(debug) -> %d", aqua_scene_feed(&s_scene, 180, 200));
    }

    if (s_toast_until_us && now > s_toast_until_us) {
        lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
        s_toast_until_us = 0;
    }

    if (!s_ready) {
        return;
    }

    /* 串口自证：'b' 直接钓走 0 号鱼（走的是和真钓鱼完全相同的
     * aqua_scene_catch 路径），'v' 把归队倒计时清零后看它从边缘游回来 */
    if (s_req_catch) {
        s_req_catch = 0;
        if (s_scene.nfish > 0) {
            const int kind = s_scene.fish[0].kind;
            aqua_fishing_set_tier(&s_fishing, &s_scene, s_fishing.tier);  /* 先收竿 */
            aqua_scene_catch(&s_scene, 0);
            ESP_LOGI(TAG, "debug catch kind=%d n=%d pend=%d", kind, s_scene.nfish,
                     s_scene.nret);
        }
    }
    if (s_req_wake) {
        s_req_wake = 0;
        for (int i = 0; i < s_scene.nret; i++) {
            s_scene.ret[i].at = s_scene.time;
        }
        ESP_LOGI(TAG, "debug wake %d pending", s_scene.nret);
    }

    const int64_t dt_us = now - s_last_frame_us;
    if (dt_us < (int64_t)FRAME_MS * 1000) {
        return;   /* 还没到下一帧 */
    }
    s_last_frame_us = now;

    float dt = (float)dt_us / 1000000.0f;
    if (dt > 0.2f) {
        dt = 0.2f;
    }

    /* 晃动 = 钓鱼键。IMU 读不到（没有硬件 / 总线出错）就静默跳过，不影响画面。 */
    {
        int ix = 0, iy = 0, iz = 0;
        if (sdgoods_hw_gyro(&ix, &iy, &iz)) {
            /* 本帧偏离（标定用）：'i' 探针会打印见过的最猛一帧，用来定阈值 */
            {
                static float prev_m;
                const float m = sqrtf((float)(ix * ix + iy * iy + iz * iz));
                const float g0 = (s_shake.base > 10.0f) ? s_shake.base : 31.0f;
                const float dev = fabsf(m - g0);
                const float jk = prev_m > 0.5f ? fabsf(m - prev_m) : 0.0f;
                prev_m = m;
                if (dev > s_dev_max) {
                    s_dev_max = dev;
                }
                if (dev / g0 > s_st_peak_g) {
                    s_st_peak_g = dev / g0;
                }
                if (jk / g0 > s_st_jerk_g) {
                    s_st_jerk_g = jk / g0;
                }
                if (dev >= SHAKE_DEV_G * g0) {
                    s_st_run++;
                    s_st_dev_frames++;
                    if (s_shake.armed) {
                        s_st_armed_frames++;
                    }
                    if (!s_shake.armed) {
                        s_st_blocked_frames++;
                    }
                    if (s_st_run > s_st_maxrun) {
                        s_st_maxrun = s_st_run;
                    }
                } else {
                    s_st_run = 0;
                }
            }
            const bool shake = shake_update(&s_shake, (float)ix, (float)iy, (float)iz, dt);
            if (s_req_imu > 0) {
                s_req_imu--;
                const float g1 = (s_shake.base > 10.0f) ? s_shake.base : 31.0f;
                ESP_LOGI(TAG, "imu x=%d y=%d z=%d m=%.1f base=%.1f consec=%d peak=%.1f "
                              "armed=%d max=%.2fg",
                         ix, iy, iz, sqrtf((float)(ix * ix + iy * iy + iz * iz)),
                         s_shake.base, (int)s_shake.consec, s_shake.peak, (int)s_shake.armed,
                         s_dev_max / g1);
                if (s_req_imu == 0) {
                    ESP_LOGI(TAG, "imu stats peak=%.2fg maxrun=%d jerk=%.2fg trig=%d "
                                  "frames=%d armed=%d blocked=%d lowrun=%d rearm=%.2f",
                             s_st_peak_g, s_st_maxrun, s_st_jerk_g, s_st_trig,
                             s_st_dev_frames, s_st_armed_frames, s_st_blocked_frames,
                             (int)s_shake.lowrun, s_shake.rearm);
                    s_dev_max = 0.0f;
                    s_st_run = 0;
                    s_st_maxrun = 0;
                    s_st_peak_g = 0.0f;
                    s_st_jerk_g = 0.0f;
                    s_st_trig = 0;
                    s_st_dev_frames = 0;
                    s_st_armed_frames = 0;
                    s_st_blocked_frames = 0;
                }
            }
            if (shake) {
                if (s_tap_us && now - s_tap_us < (int64_t)(SHAKE_AFTER_TAP * 1000000.0f)) {
                    ESP_LOGI(TAG, "shake suppressed (just tapped)");
                } else {
                    on_shake();
                }
            }
        }
    }

    const float bx = s_scene.fish[0].x, by = s_scene.fish[0].y;
    const int64_t t_draw = esp_timer_get_time();
    aqua_scene_step(&s_scene, dt);
    aqua_fishing_step(&s_fishing, &s_scene, dt);
    aqua_scene_draw(&s_scene, s_fb);
    aqua_fishing_draw(&s_fishing, &s_scene, s_fb);
    lv_obj_invalidate(s_canvas);
    if (s_req_kind_off) {
        /* 和面板点格子走完全相同的路径：改 on[] → apply（就地换鱼）→ 落盘 */
        s_req_kind_off = 0;
        const int k = s_scene.nfish > 0 ? s_scene.fish[0].kind : 0;
        if (k >= 0 && k < AQUA_MAX_KINDS) {
            s_scene.params.on[k] = 0;
            aqua_scene_apply(&s_scene);
            aqua_params_save(s_scene.style, &s_scene.params);
            aqua_panel_rebuild();
            ESP_LOGI(TAG, "kind_off %d", k);
        }
    }
    if (s_req_kind_all) {
        s_req_kind_all = 0;
        const int kn = aqua_style_kind_count(s_scene.style);
        for (int i = 0; i < kn; i++) {
            s_scene.params.on[i] = 1;
        }
        s_scene.params.count = (uint8_t)kn;
        aqua_scene_apply(&s_scene);
        aqua_params_save(s_scene.style, &s_scene.params);
        aqua_panel_rebuild();
        ESP_LOGI(TAG, "kind_all %d", kn);
    }

    if (s_req_probe) {
        s_req_probe--;
        ESP_LOGI(TAG, "k dt=%d draw=%d dx=%.2f dy=%.2f x=%.1f v=%.1f p=%d",
                 (int)(dt_us / 1000), (int)((esp_timer_get_time() - t_draw) / 1000),
                 s_scene.fish[0].x - bx, s_scene.fish[0].y - by,
                 s_scene.fish[0].x, s_scene.fish[0].vx, (int)s_scene.fish[0].pose);
    }

    /* 每 5 秒报一次实际帧率（串口一行 ~4ms，不影响观感） */
    s_frames++;
    if (now - s_fps_us > 5000000LL) {
        ESP_LOGI(TAG, "fps %.1f", (float)s_frames * 1000000.0f / (float)(now - s_fps_us));
        s_frames = 0;
        s_fps_us = now;
    }
}
