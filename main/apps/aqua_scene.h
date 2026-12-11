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
 * aqua_scene.h —— 赛博鱼缸场景模拟
 *
 * 逻辑坐标 = 屏幕像素（360x360）。原项目是 320x240，素材已按 1.5x 烘焙。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define AQUA_W        360
#define AQUA_H        360
#define AQUA_PIXELS   (AQUA_W * AQUA_H)
#define AQUA_MAX_FISH 14
#define AQUA_MAX_FOOD 28
#define AQUA_STYLES   4
#define AQUA_MAX_KINDS 13      /* 四种画风里最多的物种数（REEF 13 种） */
#define AQUA_RETURN_DELAY 30.0f /* 钓走的鱼多久之后从屏幕边缘游回来（秒） */

typedef enum {
    AQUA_LINE = 0,     /* 字符画线条 */
    AQUA_PIXEL,        /* Q 版像素 */
    AQUA_REEF,         /* 写实水草缸 */
    AQUA_NEON,         /* 霓虹 */
} aqua_style_t;

/* 每种画风一套：哪些鱼出现、几条、水草几簇、自动投喂频率 */
typedef struct {
    uint8_t on[AQUA_MAX_KINDS];   /* 1 = 这条鱼出现在缸里 */
    uint8_t count;                /* 总条数 1..8 */
    uint8_t plants;               /* 水草簇数 0..6（仅 LINE / NEON 程序化绘制） */
    uint8_t feed;                 /* 0=关 1=30s 2=90s 3=300s */
    uint8_t fishing;              /* 钓鱼：0=关 1/2/3 = 难度档（3 最友好） */
} aqua_params_t;

void aqua_params_default(aqua_style_t st, aqua_params_t *p);
void aqua_params_load(aqua_style_t st, aqua_params_t *p);
void aqua_params_save(aqua_style_t st, const aqua_params_t *p);

typedef struct {
    float x, y;
    float vx, vy;
    uint16_t pose;      /* 当前姿态序号（对 nframes 取模） */
    uint8_t  pose_tick; /* 本姿态已经显示了几帧（每 2 帧换一次姿态） */
    float speed;        /* 巡游速度 px/s */
    float size;         /* 个体尺寸系数 */
    int8_t facing;      /* +1 右 / -1 左 */
    int8_t kind;        /* 物种下标（风格内） */
    float tx, ty;       /* 当前巡游目标 */
    float retarget;     /* 距离换目标剩余秒 */
    uint8_t radius;     /* 身体半径（≈0.36*min(w,h)），用于鱼间避让（spawn 时算一次）
                         * ⚠️ 不能用精灵半宽：大鱼半宽 55px ⇒ 间距需求 115px，
                         * 7 条鱼必然两两长期"重叠"，避让每帧把坐标推开 ⇒ 原地抖。 */
    int8_t food;        /* 正在追的饵下标，-1 = 无 */
    float eat_flash;    /* 刚吃完的发光计时 */
    uint8_t in_hand;    /* 1 = 钓鱼中被"接管"：位置由 aqua_fishing 决定，
                         * 巡游/避让/绘制全部跳过（否则会被自己的转向逻辑拽走） */
    uint8_t entering;   /* 1 = 刚从屏幕外游进来：还没进到可游动的椭圆里，
                         * 这期间不做边界反弹（否则会被弹回屏幕外） */
} aqua_fish_t;

/* 被钓走的鱼：记下种类和回来的时刻。到点后从左右某一侧屏幕外游进来，
 * 和上游 fishing.lua 的行为一致（上游是 15s，这里放宽到 30s）。 */
typedef struct {
    int8_t kind;        /* 物种下标 */
    int8_t side;        /* +1 = 从左边缘游进来 / -1 = 从右边缘 */
    float  at;          /* 回来时刻（场景时间） */
} aqua_return_t;

typedef struct {
    float x, y, vy, sway;
    float life;
    bool  alive;
} aqua_food_t;

typedef struct {
    float x, y, vy, phase;
    float size;
    bool  alive;
} aqua_bubble_t;

typedef struct {
    aqua_style_t style;
    aqua_params_t params;
    aqua_fish_t  fish[AQUA_MAX_FISH];
    int          nfish;
    aqua_food_t  food[AQUA_MAX_FOOD];
    aqua_bubble_t bubble[18];
    float        time;
    float        surface_y;
    float        sand_y;
    uint32_t     rng;
    int          feeds;         /* 累计投喂次数 */
    float        last_feed;     /* 上次投喂时刻 */
    float        feed_x;        /* 最近一次投喂落点（画涟漪用） */
    float        fullness;      /* 0 饿 .. 1 饱 */
    aqua_return_t ret[AQUA_MAX_FISH];  /* 被钓走、等待游回来的鱼 */
    int          nret;
} aqua_scene_t;

/* 初始化/切换风格：重建鱼群、背景。返回 false 表示资源缺失。 */
bool aqua_scene_init(aqua_scene_t *s, aqua_style_t style);

/* 推进模拟（dt 秒）。 */
void aqua_scene_step(aqua_scene_t *s, float dt);

/* 参数改动后立即生效（重排鱼群 + 重画背景）。 */
void aqua_scene_apply(aqua_scene_t *s);

/* 渲染到 RGB565 画布（格式与 LV_COLOR_16_SWAP 匹配）。 */
void aqua_scene_draw(aqua_scene_t *s, uint16_t *fb);

/* 在 (x,y) 撒一把饵（屏幕坐标）。返回实际落下的颗粒数。 */
int  aqua_scene_feed(aqua_scene_t *s, int x, int y);

/* 钓走第 idx 条鱼：立刻从鱼群里移除（整缸少一条），并记下
 * AQUA_RETURN_DELAY 秒之后从左右某一侧的屏幕外游回来。
 * 返回 false = 下标无效。调用后鱼的下标会前移，钓鱼层必须把 hooked 置 -1。 */
bool aqua_scene_catch(aqua_scene_t *s, int idx);

/* 风格中文名 / 英文名 */
const char *aqua_style_name_cn(aqua_style_t st);
const char *aqua_style_name_en(aqua_style_t st);

/* 当前画风的物种数 / 第 kind 种鱼对应的精灵名（选鱼面板画缩略图用） */
int aqua_style_kind_count(aqua_style_t st);
const char *aqua_style_kind_sprite(aqua_style_t st, int kind);

/* 当前饱和/饥饿（0 空缸 .. 1 吃得很饱），用于状态显示 */
float aqua_scene_fullness(const aqua_scene_t *s);
