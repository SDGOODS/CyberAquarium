/*
 * 赛博鱼缸（Cyber Aquarium）—— 谷仓次元屏移植版
 * https://github.com/SDGOODS/CyberAquarium
 *
 * Copyright (c) 2026 深圳希德创新网络有限公司 (SDGOODS)
 * 玩法与美术移植自 clocteck/holocubic-apps 的 CyberAquarium（GPL-3.0）
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * aqua_fishing.c —— 钓鱼小游戏
 *
 * 上游 fishing.lua 的核心是「单键 + 六个阶段」，这里一一对应：
 *   idle → cast(0.70s) → wait → hooked(窗口 0.56/1.0/1.5s) → lift(1.10s) → 落回
 * 任何阶段点一下都能收线；窗口内点一下是提竿。
 *
 * 移植时的三处改动：
 *   1. 钓到的鱼不消失：计完数从空中落回水面（drop 0.55s），继续在缸里游。
 *      上游是移除鱼并在 15s 后从屏幕边缘游回，这里改成"原地放回"，
 *      因为本工程的鱼群是按选中鱼种确定的，移除会破坏"选中即出现"的规则。
 *   2. 坐标重排到 360 圆屏：竿柄 (65,118)、竿长 112~132、主线 76~116，
 *      饵落点 124..192 × 139..165，全部在半径 180 的圆内。
 *   3. 鱼在空中会按比例缩小（aqua_blit_scaled 最近邻），上游是 1→0.12。
 */

#include "aqua_fishing.h"

#include <math.h>
#include <string.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_random.h"
#include "nvs.h"
#include "aqua_assets.h"

static const char *TAG = "aqua_fishing";

/* ---------------------------------------------------------------- 几何 */
/* 竿几乎贴着水线（-20°）：360 圆屏的水面在 y=62，圆顶部只剩一条窄带，
 * -38° 的斜竿会让手柄整个泡进水里，像插在缸底。 */
#define F_BUTT_X     54.0f
#define F_BUTT_Y     78.0f
#define F_ROD_MIN    118.0f
#define F_ROD_MAX    134.0f
#define F_COS        0.940f     /* cos(-20°) */
#define F_SIN       -0.342f     /* sin(-20°) */
#define F_LINE_MIN   76.0f
#define F_LINE_MAX   112.0f
#define F_PEAK_Y     24.0f      /* 提竿时鱼被拉到的最高点 */
#define F_CNT_X      246.0f     /* 计数板（鱼飞到这里）——放右侧，避开竿尖 (172,35) */
#define F_CNT_Y      44.0f

/* ---------------------------------------------------------------- 时序 */
#define T_CAST       0.70f
#define T_REEL       0.38f
#define T_RISE       0.48f
#define T_FLY        0.62f
#define T_DROP       0.55f
#define T_SPLASH     0.55f

typedef struct {
    float window;      /* 提竿窗口 */
    float first_wait;  /* 抛竿后第一次找鱼 */
    float wait;        /* 换鱼间隔 */
    float interest;    /* 咬钩系数 */
} tier_def_t;

static const tier_def_t k_tier[4] = {
    { 0.00f, 0.0f, 0.0f, 0.00f },   /* 0 = 关 */
    { 0.56f, 2.05f, 1.80f, 0.69f },
    { 1.00f, 0.40f, 1.35f, 0.85f },
    { 1.50f, 0.00f, 1.00f, 1.00f },  /* 3 = 默认，最友好 */
};

#define PI 3.14159265f

/* ---------------------------------------------------------------- 小工具 */
static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float mixf(float a, float b, float t)
{
    return a + (b - a) * t;
}

static inline float easef(float t)
{
    return t * t * (3.0f - 2.0f * t);
}

static inline float rndf(aqua_fishing_t *g)
{
    g->rng = g->rng * 1664525u + 1013904223u;
    return (float)((g->rng >> 8) & 0xFFFFFFu) / 16777216.0f;
}

static inline float rr(aqua_fishing_t *g, float lo, float hi)
{
    return lo + (hi - lo) * rndf(g);
}

static inline uint16_t c565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3));
}

static inline uint16_t to_fb(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));   /* LV_COLOR_16_SWAP */
}

static inline void put_px(uint16_t *fb, int x, int y, uint16_t c)
{
    if ((unsigned)x < (unsigned)AQUA_W && (unsigned)y < (unsigned)AQUA_H) {
        fb[(size_t)y * AQUA_W + x] = c;
    }
}

static void draw_line(uint16_t *fb, float x0, float y0, float x1, float y1,
                      uint16_t c, int w)
{
    int ix0 = (int)(x0 + 0.5f), iy0 = (int)(y0 + 0.5f);
    int ix1 = (int)(x1 + 0.5f), iy1 = (int)(y1 + 0.5f);
    int dx = ix1 - ix0, dy = iy1 - iy0;
    int steps = (dx < 0 ? -dx : dx);
    if ((dy < 0 ? -dy : dy) > steps) {
        steps = (dy < 0 ? -dy : dy);
    }
    if (steps <= 0) {
        put_px(fb, ix0, iy0, c);
        return;
    }
    const int half = w / 2;
    for (int i = 0; i <= steps; i++) {
        int px = ix0 + dx * i / steps;
        int py = iy0 + dy * i / steps;
        for (int oy = -half; oy <= half; oy++) {
            for (int ox = -half; ox <= half; ox++) {
                put_px(fb, px + ox, py + oy, c);
            }
        }
    }
}

/* 椭圆环（水花用）：只在圆周上打点，不做填充 */
static void draw_ring(uint16_t *fb, float cx, float cy, float rx, float ry,
                      uint16_t c, int skip)
{
    if (rx < 1.0f || ry < 0.5f) {
        return;
    }
    const int n = 96;
    for (int i = 0; i < n; i += (skip > 0 ? skip : 1)) {
        float a = (float)i / (float)n * 2.0f * PI;
        int px = (int)(cx + cosf(a) * rx);
        int py = (int)(cy + sinf(a) * ry);
        put_px(fb, px, py, c);
    }
}

static void draw_disc(uint16_t *fb, int cx, int cy, int r, uint16_t c)
{
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r * r) {
                put_px(fb, cx + dx, cy + dy, c);
            }
        }
    }
}

/* 3x5 点阵数字（计数板用；canvas 没有字体，手写一张就够） */
static const uint8_t k_digits[10][5] = {
    { 7, 5, 5, 5, 7 }, { 2, 6, 2, 2, 7 }, { 7, 1, 7, 4, 7 }, { 7, 1, 7, 1, 7 },
    { 5, 5, 7, 1, 1 }, { 7, 4, 7, 1, 7 }, { 7, 4, 7, 5, 7 }, { 7, 1, 1, 1, 1 },
    { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 },
};

static void draw_number(uint16_t *fb, int x, int y, int value, uint16_t c)
{
    char buf[8];
    snprintf(buf, sizeof(buf), "%d", value > 999 ? 999 : (value < 0 ? 0 : value));
    int n = (int)strlen(buf);
    for (int i = 0; i < n; i++) {
        int d = buf[i] - '0';
        int bx = x + i * 8;
        for (int row = 0; row < 5; row++) {
            uint8_t bits = k_digits[d][row];
            for (int col = 0; col < 3; col++) {
                if (bits & (4 >> col)) {
                    /* 2x2 放大：10px 高的数字在 360 屏上才看得清 */
                    put_px(fb, bx + col * 2, y + row * 2, c);
                    put_px(fb, bx + col * 2 + 1, y + row * 2, c);
                    put_px(fb, bx + col * 2, y + row * 2 + 1, c);
                    put_px(fb, bx + col * 2 + 1, y + row * 2 + 1, c);
                }
            }
        }
    }
}

/* ---------------------------------------------------------------- 状态机 */
const char *aqua_fishing_phase_name(aqua_fishing_phase_t p)
{
    switch (p) {
    case AQUA_FISHING_OFF:    return "off";
    case AQUA_FISHING_IDLE:   return "idle";
    case AQUA_FISHING_CAST:   return "cast";
    case AQUA_FISHING_WAIT:   return "wait";
    case AQUA_FISHING_HOOKED: return "hooked";
    case AQUA_FISHING_EMPTY:  return "empty";
    case AQUA_FISHING_REEL:   return "reel";
    case AQUA_FISHING_LIFT:   return "lift";
    case AQUA_FISHING_DROP:   return "drop";
    default:                  return "?";
    }
}

float aqua_fishing_window(int tier)
{
    if (tier < 0 || tier > 3) {
        return 0.0f;
    }
    return k_tier[tier].window;
}

bool aqua_fishing_active(const aqua_fishing_t *g)
{
    return g->phase != AQUA_FISHING_OFF;
}

static void enter(aqua_fishing_t *g, aqua_scene_t *s, aqua_fishing_phase_t p)
{
    g->phase = p;
    g->t0 = s->time;
    ESP_LOGI(TAG, "phase %s (count=%d)", aqua_fishing_phase_name(p), g->count);
}

static float elapsed(const aqua_fishing_t *g, const aqua_scene_t *s)
{
    return s->time - g->t0;
}

/* 咬钩后竿尖/饵的两次抖动（上游是 0.20s 的 7px + 0.24s 的 5px 脉冲） */
static float tug_at(const aqua_fishing_t *g, const aqua_scene_t *s)
{
    if (g->phase != AQUA_FISHING_HOOKED) {
        return 0.0f;
    }
    const float t = elapsed(g, s);
    if (t >= 0.0f && t < 0.20f) {
        return 7.0f * sinf(PI * t / 0.20f);
    }
    if (t >= 0.23f && t < 0.47f) {
        return 5.0f * sinf(PI * (t - 0.23f) / 0.24f);
    }
    return 0.0f;
}

static void rod_tip(const aqua_fishing_t *g, const aqua_scene_t *s, float *tx, float *ty)
{
    float x = F_BUTT_X + g->rod_len * F_COS;
    float y = F_BUTT_Y + g->rod_len * F_SIN;
    switch (g->phase) {
    case AQUA_FISHING_CAST: {
        float p = clampf(elapsed(g, s) / T_CAST, 0.0f, 1.0f);
        y += 6.0f * sinf(PI * p);
        break;
    }
    case AQUA_FISHING_LIFT: {
        float p = clampf(elapsed(g, s) / (T_RISE + T_FLY), 0.0f, 1.0f);
        y -= 7.0f * sinf(PI * p);
        break;
    }
    case AQUA_FISHING_HOOKED:
        y += tug_at(g, s) * 0.45f;
        break;
    default:
        break;
    }
    *tx = x;
    *ty = y;
}

static void bait_pos(const aqua_fishing_t *g, const aqua_scene_t *s, float *bx, float *by)
{
    float tx, ty;
    rod_tip(g, s, &tx, &ty);
    const float sl = sinf(g->swing);
    const float cl = cosf(g->swing);
    const float L = g->line_len;

    switch (g->phase) {
    case AQUA_FISHING_CAST: {
        float p = clampf(elapsed(g, s) / T_CAST, 0.0f, 1.0f);
        float e = easef(p);
        *bx = tx + sl * L * e + 10.0f * sinf(PI * e);
        *by = ty + cl * L * e;
        break;
    }
    case AQUA_FISHING_WAIT:
    case AQUA_FISHING_HOOKED:
    case AQUA_FISHING_EMPTY: {
        float tug = tug_at(g, s);
        *bx = tx + sl * L;
        *by = ty + cl * L + tug;
        break;
    }
    case AQUA_FISHING_REEL: {
        float p = easef(clampf(elapsed(g, s) / T_REEL, 0.0f, 1.0f));
        *bx = mixf(g->x0, tx + sl * 8.0f, p);
        *by = mixf(g->y0, ty + cl * 10.0f, p);
        break;
    }
    case AQUA_FISHING_LIFT:
    case AQUA_FISHING_DROP:
        *bx = g->from_x;
        *by = g->from_y;
        break;
    default:   /* IDLE / OFF */
        *bx = tx + sl * 8.0f;
        *by = ty + cl * 10.0f;
        break;
    }
}

/* ---------------------------------------------------------------- 存档 */
#define FISHING_NVS_NS "aqua"
#define FISHING_NVS_KEY "fcount"

static void count_load(aqua_fishing_t *g)
{
    nvs_handle_t h;
    int32_t v = 0;
    if (nvs_open(FISHING_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_i32(h, FISHING_NVS_KEY, &v) != ESP_OK) {
            v = 0;
        }
        nvs_close(h);
    }
    g->count = (int)v;
}

static void count_save(const aqua_fishing_t *g)
{
    nvs_handle_t h;
    if (nvs_open(FISHING_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_i32(h, FISHING_NVS_KEY, (int32_t)g->count) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

/* ---------------------------------------------------------------- 公共接口 */
void aqua_fishing_init(aqua_fishing_t *g, aqua_scene_t *s, int tier)
{
    memset(g, 0, sizeof(*g));
    g->rng = esp_random() | 1u;
    g->tier = (uint8_t)(tier < 0 ? 0 : (tier > 3 ? 3 : tier));
    g->rod_len = 122.0f;
    g->line_len = 96.0f;
    g->lure = -1;
    g->last_lure = -1;
    g->hooked = -1;
    g->splash_t = -1.0f;
    count_load(g);
    g->phase = g->tier ? AQUA_FISHING_IDLE : AQUA_FISHING_OFF;
    g->t0 = s->time;
    ESP_LOGI(TAG, "init tier=%d count=%d", g->tier, g->count);
}

static void unhook(aqua_fishing_t *g, aqua_scene_t *s, bool reposition)
{
    if (g->hooked >= 0 && g->hooked < s->nfish) {
        aqua_fish_t *f = &s->fish[g->hooked];
        f->in_hand = 0;
        if (reposition) {
            f->x = g->drop_x;
            f->y = s->surface_y + 14.0f;
            f->vx = f->facing * 12.0f;
            f->vy = 30.0f;
            f->retarget = 0.0f;      /* 下一帧自己挑巡游目标 */
            f->food = -1;
            ESP_LOGI(TAG, "release fish=%d at (%.0f,%.0f) nfish=%d", g->hooked,
                     f->x, f->y, s->nfish);
        }
    }
    g->hooked = -1;
}

void aqua_fishing_set_tier(aqua_fishing_t *g, aqua_scene_t *s, int tier)
{
    tier = tier < 0 ? 0 : (tier > 3 ? 3 : tier);
    if (g->hooked >= 0) {
        unhook(g, s, false);
    }
    g->tier = (uint8_t)tier;
    g->lure = -1;
    g->splash_t = -1.0f;
    g->phase = tier ? AQUA_FISHING_IDLE : AQUA_FISHING_OFF;
    g->t0 = s->time;
    ESP_LOGI(TAG, "tier -> %d", tier);
}

static void start_lift(aqua_fishing_t *g, aqua_scene_t *s)
{
    g->from_x = g->bx;
    g->from_y = g->by;
    g->air_x = g->bx;
    g->air_y = g->by;
    g->air_scale = 1.0f;
    g->splash_t = s->time;               /* 鱼出水的水花 */
    g->splash_x = g->bx;
    enter(g, s, AQUA_FISHING_LIFT);
}

static void hook(aqua_fishing_t *g, aqua_scene_t *s, int idx)
{
    g->hooked = idx;
    s->fish[idx].in_hand = 1;
    g->lure = -1;
    g->nibble = 0.0f;
    g->window_end = s->time + k_tier[g->tier].window;
    enter(g, s, AQUA_FISHING_HOOKED);
    ESP_LOGI(TAG, "hook fish=%d kind=%d window=%.2fs", idx, s->fish[idx].kind,
             k_tier[g->tier].window);
}

void aqua_fishing_press(aqua_fishing_t *g, aqua_scene_t *s)
{
    if (!g->tier) {
        return;
    }
    switch (g->phase) {
    case AQUA_FISHING_IDLE:
        g->rod_len = rr(g, F_ROD_MIN, F_ROD_MAX);
        g->line_len = rr(g, F_LINE_MIN, F_LINE_MAX);
        g->swing = 0.0f;
        g->swing_v = 0.0f;
        g->splash_t = -1.0f;
        g->lure = -1;
        rod_tip(g, s, &g->x0, &g->y0);
        g->y0 += 8.0f;
        enter(g, s, AQUA_FISHING_CAST);
        ESP_LOGI(TAG, "cast rod=%.0f line=%.0f", g->rod_len, g->line_len);
        break;

    case AQUA_FISHING_HOOKED:
        if (s->time <= g->window_end) {
            start_lift(g, s);
        } else {
            ESP_LOGW(TAG, "press after window");
        }
        break;

    case AQUA_FISHING_CAST:
    case AQUA_FISHING_WAIT:
    case AQUA_FISHING_EMPTY:
        g->x0 = g->bx;
        g->y0 = g->by;
        g->lure = -1;
        enter(g, s, AQUA_FISHING_REEL);
        break;

    case AQUA_FISHING_REEL:
    case AQUA_FISHING_LIFT:
    case AQUA_FISHING_DROP:
    default:
        break;      /* 收线/提竿动画中不接受新输入 */
    }
}

/* 等待阶段：找鱼 → 吸引 → 咬钩判定 */
static void wait_step(aqua_fishing_t *g, aqua_scene_t *s, float dt)
{
    const tier_def_t *td = &k_tier[g->tier];

    if (g->lure < 0 && s->time >= g->visit_at) {
        int best = -1;
        float best_sc = 1e9f;
        for (int i = 0; i < s->nfish; i++) {
            const aqua_fish_t *f = &s->fish[i];
            if (f->in_hand || f->kind < 0) {
                continue;
            }
            float dx = f->x - g->bx;
            float dy = f->y - g->by;
            float sc = sqrtf(dx * dx + dy * dy) + rndf(g) * 36.0f;
            if (i == g->last_lure) {
                sc += 48.0f;         /* 同一条鱼别连着来 */
            }
            if (sc < best_sc) {
                best_sc = sc;
                best = i;
            }
        }
        if (best >= 0) {
            g->lure = best;
            g->give_up_at = s->time + clampf(best_sc / 38.0f + 2.0f, 2.8f, 6.0f);
            ESP_LOGI(TAG, "lure fish=%d score=%.0f", best, best_sc);
        } else {
            g->visit_at = s->time + 0.5f;
        }
    }

    if (g->lure >= 0 && g->lure < s->nfish) {
        aqua_fish_t *f = &s->fish[g->lure];
        if (f->in_hand) {
            g->lure = -1;
        } else {
            /* 只改期望目标，速度/避让仍由场景层算 —— 鱼是"游"过去的 */
            f->tx = g->bx;
            f->ty = g->by;
            f->retarget = 0.4f;
            if (s->time >= g->give_up_at) {
                g->last_lure = g->lure;
                g->lure = -1;
                g->nibble = 0.0f;
                g->visit_at = s->time + td->wait * 0.35f;
                ESP_LOGI(TAG, "give up fish=%d", g->last_lure);
            }
        }
    }

    /* 咬钩判定：鱼嘴（中心前 8px）进到饵 14px 内，且待够 0.22s 才掷骰子。
     * 没有这 0.22s 的话，鱼一进圈就几乎必咬，看不到"试探"的过程。 */
    int in_range = -1;
    float best_d2 = 14.0f * 14.0f;
    for (int i = 0; i < s->nfish; i++) {
        const aqua_fish_t *f = &s->fish[i];
        if (f->in_hand || f->kind < 0) {
            continue;
        }
        float mx = f->x + (float)f->facing * 8.0f;
        float dx = mx - g->bx;
        float dy = f->y - g->by;
        float d2 = dx * dx + dy * dy;
        if (d2 < best_d2) {
            best_d2 = d2;
            in_range = i;
        }
    }

    if (in_range < 0) {
        g->nibble = fmaxf(0.0f, g->nibble - dt * 2.0f);
        return;
    }
    g->nibble += dt;
    if (g->nibble < 0.22f) {
        return;
    }
    const float hunger = clampf(1.0f - s->fullness, 0.0f, 1.0f);
    const float prob = (0.77f + 0.05f * hunger) * td->interest;
    if (rndf(g) < prob) {
        hook(g, s, in_range);
        return;
    }
    g->last_lure = in_range;
    g->lure = -1;
    g->nibble = 0.0f;
    g->visit_at = s->time + td->wait * rr(g, 0.7f, 1.5f);
    ESP_LOGI(TAG, "nibble, no bite (p=%.2f)", prob);
}

void aqua_fishing_step(aqua_fishing_t *g, aqua_scene_t *s, float dt)
{
    if (!g->tier) {
        g->phase = AQUA_FISHING_OFF;
        return;
    }
    if (dt > 0.1f) {
        dt = 0.1f;
    }

    /* 线的阻尼摆：目标角度 0（垂直），咬钩时被鱼拽一下 */
    float target = 0.0f;
    if (g->phase == AQUA_FISHING_HOOKED) {
        target = 0.10f * (float)(g->hooked >= 0 ? s->fish[g->hooked].facing : 1);
    }
    g->swing_v += ((target - g->swing) * 46.0f - 7.0f * g->swing_v) * dt;
    g->swing = clampf(g->swing + g->swing_v * dt, -0.42f, 0.42f);

    float bx, by;
    bait_pos(g, s, &bx, &by);
    g->bx = bx;
    g->by = by;

    switch (g->phase) {
    case AQUA_FISHING_OFF:
        break;

    case AQUA_FISHING_IDLE:
        break;

    case AQUA_FISHING_CAST:
        if (g->splash_t < 0.0f && by >= s->surface_y) {
            g->splash_t = s->time;
            g->splash_x = bx;
            ESP_LOGI(TAG, "bait hits water at %.0f", bx);
        }
        if (elapsed(g, s) >= T_CAST) {
            g->visit_at = s->time + k_tier[g->tier].first_wait
                        + k_tier[g->tier].wait * rr(g, 0.7f, 1.7f);
            g->lure = -1;
            g->nibble = 0.0f;
            enter(g, s, AQUA_FISHING_WAIT);
        }
        break;

    case AQUA_FISHING_WAIT:
        wait_step(g, s, dt);
        break;

    case AQUA_FISHING_HOOKED: {
        if (g->hooked < 0 || g->hooked >= s->nfish) {
            enter(g, s, AQUA_FISHING_EMPTY);
            break;
        }
        aqua_fish_t *f = &s->fish[g->hooked];
        /* 鱼嘴叼住饵：中心退到饵后面「半个身位」。固定 9px 对鲸鲨这种大鱼
         * 会让饵整个陷进头里，按身体半径算才贴得准。 */
        float nose = (float)f->radius * 0.85f;
        if (nose < 8.0f) nose = 8.0f;
        if (nose > 26.0f) nose = 26.0f;
        f->x = g->bx - (float)f->facing * nose;
        f->y = g->by;
        f->vx = 0.0f;
        f->vy = 0.0f;
        if (s->time > g->window_end) {
            ESP_LOGI(TAG, "window expired");
            f->in_hand = 0;
            g->hooked = -1;
            g->last_lure = -1;
            enter(g, s, AQUA_FISHING_EMPTY);
        }
        break;
    }

    case AQUA_FISHING_EMPTY:
        break;

    case AQUA_FISHING_REEL:
        if (elapsed(g, s) >= T_REEL) {
            enter(g, s, AQUA_FISHING_IDLE);
        }
        break;

    case AQUA_FISHING_LIFT: {
        const float t = elapsed(g, s);
        if (t < T_RISE) {
            float u = 1.0f - (1.0f - t / T_RISE) * (1.0f - t / T_RISE);
            g->air_x = mixf(g->from_x, g->from_x - 10.0f, u);
            g->air_y = mixf(g->from_y, F_PEAK_Y, u);
            g->air_scale = 1.0f;
        } else {
            float u = clampf((t - T_RISE) / T_FLY, 0.0f, 1.0f);
            float e = easef(u);
            g->air_x = mixf(g->from_x - 10.0f, F_CNT_X, e);
            g->air_y = mixf(F_PEAK_Y, F_CNT_Y, e) - 6.0f * sinf(PI * u);
            g->air_scale = mixf(1.0f, 0.30f, e);
            if (u >= 1.0f) {
                g->count++;
                count_save(g);
                g->drop_x = clampf(g->from_x, 96.0f, 264.0f);
                enter(g, s, AQUA_FISHING_DROP);
                ESP_LOGI(TAG, "caught #%d, drop back at %.0f", g->count, g->drop_x);
            }
        }
        break;
    }

    case AQUA_FISHING_DROP: {
        float u = clampf(elapsed(g, s) / T_DROP, 0.0f, 1.0f);
        g->air_x = mixf(F_CNT_X, g->drop_x, easef(u));
        g->air_y = mixf(F_CNT_Y, s->surface_y + 8.0f, u * u);   /* 越来越快 */
        g->air_scale = mixf(0.30f, 1.0f, easef(u));
        if (u >= 1.0f) {
            g->splash_t = s->time;
            g->splash_x = g->drop_x;
            unhook(g, s, true);          /* 鱼放回缸里，继续游 */
            enter(g, s, AQUA_FISHING_IDLE);
        }
        break;
    }
    }
}

/* ---------------------------------------------------------------- 绘制 */
static void fish_frame(const aqua_scene_t *s, const aqua_fish_t *f,
                       const aqua_spr_t **out_sp, int *out_frame)
{
    *out_sp = NULL;
    *out_frame = 0;
    if (f->kind < 0) {
        return;
    }
    const char *nm = aqua_style_kind_sprite(s->style, f->kind);
    if (!nm) {
        return;
    }
    const aqua_spr_t *sp = aqua_spr(nm);
    if (!sp) {
        return;
    }
    const int nf = sp->hdr->nframes;
    const int left_n = sp->hdr->total - nf;
    int frame = (nf > 0) ? (int)(f->pose % (uint16_t)nf) : 0;
    if (f->facing < 0 && left_n > 0) {
        frame = nf + (frame % left_n);
    }
    *out_sp = sp;
    *out_frame = frame;
}

static void draw_rod(uint16_t *fb, const aqua_fishing_t *g, const aqua_scene_t *s)
{
    float tx, ty;
    rod_tip(g, s, &tx, &ty);
    const float bow = clampf(g->swing * 6.0f + g->swing_v * 0.8f, -5.0f, 5.0f);

    const uint16_t c_butt = to_fb(c565(96, 66, 40));
    const uint16_t c_mid = to_fb(c565(160, 118, 72));
    const uint16_t c_tip = to_fb(c565(222, 200, 160));

    float px = F_BUTT_X, py = F_BUTT_Y;
    for (int i = 1; i <= 9; i++) {
        float t = (float)i / 9.0f;
        float x = mixf(F_BUTT_X, tx, t);
        float y = mixf(F_BUTT_Y, ty, t) + bow * 4.0f * t * (1.0f - t);
        uint16_t c = (i <= 2) ? c_butt : (i <= 5 ? c_mid : c_tip);
        int w = (i <= 2) ? 4 : (i <= 5 ? 3 : 2);
        draw_line(fb, px, py, x, y, c, w);
        px = x;
        py = y;
    }
    /* 握把上的一颗导环：半径 3px 的圆环只有 96 分之一能落在像素上，
     * 画出来是个白方块，所以直接用一个 2x2 的点 */
    {
        uint16_t g = to_fb(c565(150, 178, 186));
        put_px(fb, (int)(F_BUTT_X + 13.0f), (int)(F_BUTT_Y + 1.0f), g);
        put_px(fb, (int)(F_BUTT_X + 14.0f), (int)(F_BUTT_Y + 1.0f), g);
        put_px(fb, (int)(F_BUTT_X + 13.0f), (int)(F_BUTT_Y + 2.0f), g);
        put_px(fb, (int)(F_BUTT_X + 14.0f), (int)(F_BUTT_Y + 2.0f), g);
    }
}

static void draw_string_line(uint16_t *fb, float tx, float ty, float bx, float by,
                             float bow)
{
    const uint16_t c = to_fb(c565(196, 226, 230));
    float px = tx, py = ty;
    for (int i = 1; i <= 6; i++) {
        float t = (float)i / 6.0f;
        float x = mixf(tx, bx, t) + bow * 4.0f * t * (1.0f - t);
        float y = mixf(ty, by, t);
        draw_line(fb, px, py, x, y, c, 1);
        px = x;
        py = y;
    }
}

static void draw_bait(uint16_t *fb, float x, float y, float tug)
{
    int r = 5 - (int)(tug / 3.5f);
    if (r < 3) {
        r = 3;
    }
    draw_disc(fb, (int)x, (int)y, r, to_fb(c565(120, 78, 40)));
    draw_disc(fb, (int)x, (int)y, r - 1, to_fb(c565(206, 148, 84)));
    put_px(fb, (int)x - 1, (int)y - 1, to_fb(c565(255, 232, 176)));
}

static void draw_crumbs(uint16_t *fb, float x, float y, float age, int facing)
{
    static const int8_t cr[5][2] = { { 13, -9 }, { -9, -8 }, { 15, 4 }, { -11, 5 }, { 4, 10 } };
    for (int burst = 0; burst < 2; burst++) {
        float t = (age - (float)burst * 0.23f) / 0.45f;
        if (t < 0.0f || t >= 1.0f) {
            continue;
        }
        float spread = 0.24f + 0.95f * t;
        for (int i = 0; i < 5; i++) {
            if (t > 0.5f && (i & 1)) {
                continue;            /* 后半程只留一半，模拟淡出 */
            }
            float px = x + (float)facing * cr[i][0] * spread;
            float py = y + (float)cr[i][1] * spread + 6.0f * t * t;
            put_px(fb, (int)px, (int)py, to_fb(c565(255, 222, 140)));
            put_px(fb, (int)px + 1, (int)py, to_fb(c565(232, 160, 82)));
        }
    }
}

static void draw_splash(uint16_t *fb, const aqua_fishing_t *g, const aqua_scene_t *s)
{
    if (g->splash_t < 0.0f) {
        return;
    }
    float age = s->time - g->splash_t;
    if (age < 0.0f || age > T_SPLASH) {
        return;
    }
    const uint16_t c = to_fb(c565(190, 240, 255));
    for (int k = 0; k < 3; k++) {
        float u = (age - (float)k * 0.09f) / 0.46f;
        if (u < 0.0f || u > 1.0f) {
            continue;
        }
        float rx = 8.0f + 40.0f * u;
        draw_ring(fb, g->splash_x, s->surface_y, rx, 3.0f + 4.0f * u, c, u > 0.5f ? 3 : 1);
    }
    /* 水珠 */
    for (int i = 0; i < 4; i++) {
        float t = age / T_SPLASH;
        float vx = (float)(i - 2) * 16.0f;
        float yy = s->surface_y - (58.0f * t - 96.0f * t * t);
        if (yy > s->surface_y) {
            continue;
        }
        put_px(fb, (int)(g->splash_x + vx * t), (int)yy, c);
    }
}

static void draw_counter(uint16_t *fb, const aqua_fishing_t *g)
{
    const uint16_t icon = to_fb(c565(196, 236, 236));
    /* 小鱼图标（三角 + 尾），位置跟 F_CNT_X 对齐 */
    draw_line(fb, 232, 44, 242, 39, icon, 2);
    draw_line(fb, 232, 44, 242, 49, icon, 2);
    draw_line(fb, 242, 39, 242, 49, icon, 2);
    draw_line(fb, 242, 44, 248, 40, icon, 1);
    draw_line(fb, 242, 44, 248, 48, icon, 1);
    draw_number(fb, 254, 36, g->count, to_fb(c565(232, 248, 240)));
}

void aqua_fishing_draw(const aqua_fishing_t *g, const aqua_scene_t *s, uint16_t *fb)
{
    if (!fb || g->phase == AQUA_FISHING_OFF) {
        return;
    }

    float tx, ty, bx, by;
    rod_tip(g, s, &tx, &ty);
    bait_pos(g, s, &bx, &by);
    const float tug = tug_at(g, s);

    draw_rod(fb, g, s);

    /* 线 + 饵：提竿/落回阶段饵已经不在水里了 */
    if (g->phase != AQUA_FISHING_LIFT && g->phase != AQUA_FISHING_DROP) {
        float bow = clampf((by - ty) * (0.10f * g->swing + 0.02f * g->swing_v), -12.0f, 12.0f);
        draw_string_line(fb, tx, ty, bx, by, bow);
        draw_bait(fb, bx, by, tug);
    } else {
        /* 鱼飞出去以后，线只在竿尖留一小段 */
        draw_string_line(fb, tx, ty, tx + 2.0f, ty + 14.0f, 0.0f);
    }

    /* 咬钩中的鱼：叼在饵上 */
    if (g->phase == AQUA_FISHING_HOOKED && g->hooked >= 0 && g->hooked < s->nfish) {
        const aqua_fish_t *f = &s->fish[g->hooked];
        const aqua_spr_t *sp = NULL;
        int frame = 0;
        fish_frame(s, f, &sp, &frame);
        if (sp) {
            aqua_blit(fb, AQUA_W, AQUA_H, sp, frame,
                      (int)(f->x + 0.5f), (int)(f->y + 0.5f));
        }
        draw_crumbs(fb, bx, by, elapsed(g, s), f->facing);
    }

    /* 空中的鱼（提竿飞出 / 落回） */
    if ((g->phase == AQUA_FISHING_LIFT || g->phase == AQUA_FISHING_DROP) &&
        g->hooked >= 0 && g->hooked < s->nfish) {
        const aqua_fish_t *f = &s->fish[g->hooked];
        const aqua_spr_t *sp = NULL;
        int frame = 0;
        fish_frame(s, f, &sp, &frame);
        if (sp) {
            aqua_blit_scaled(fb, AQUA_W, AQUA_H, sp, frame,
                             (int)(g->air_x + 0.5f), (int)(g->air_y + 0.5f), g->air_scale);
        }
    }

    draw_splash(fb, g, s);
    draw_counter(fb, g);
}
