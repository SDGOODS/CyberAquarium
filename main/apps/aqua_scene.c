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
 * aqua_scene.c —— 赛博鱼缸：鱼群模拟 + 四种画风渲染
 */

#include "aqua_scene.h"
#include "aqua_assets.h"

#include <string.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "nvs.h"
#include "lvgl.h"

static const char *TAG = "aqua_scene";

/* ============================ 颜色 ============================ */

static inline uint16_t c565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* 素材和画面缓冲区都是「送屏字节序」；程序化颜色统一在这里转换 */
static inline uint16_t to_fb(uint16_t v)
{
#if LV_COLOR_16_SWAP
    return (uint16_t)((v << 8) | (v >> 8));
#else
    return v;
#endif
}

static inline uint16_t lerp565(uint16_t a, uint16_t b, float t)
{
    int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
    int br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
    int r = ar + (int)((br - ar) * t + 0.5f);
    int g = ag + (int)((bg - ag) * t + 0.5f);
    int bl = ab + (int)((bb - ab) * t + 0.5f);
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

/* ============================ 风格表 ============================ */

typedef struct {
    const char *cn;
    const char *en;
    const char *sprites[AQUA_MAX_FISH];
    int  count;
    int  nfish;
    float speed_min, speed_max;
    float size_min, size_max;
} style_def_t;

static const style_def_t s_styles[AQUA_STYLES] = {
    [AQUA_LINE] = {
        .cn = "线条", .en = "LINE",
        /* plume（羽毛鱼）字符密度太高，1.5x 后糊成网格，不放进圆屏 */
        .sprites = { "line_large", "line_x_tail", "line_minnow", "line_tetra",
                     "line_blue_dart", "line_pink_tetra", "line_jelly" },
        .count = 7, .nfish = 6,
        .speed_min = 20, .speed_max = 24, .size_min = 1.0f, .size_max = 1.0f,
    },
    [AQUA_PIXEL] = {
        .cn = "像素", .en = "PIXEL",
        .sprites = { "chibi_clown", "chibi_ranchu", "chibi_flying", "chibi_moon",
                     "chibi_whale", "chibi_koi", "chibi_manta", "chibi_sail" },
        .count = 8, .nfish = 6,
        .speed_min = 20, .speed_max = 24, .size_min = 1.0f, .size_max = 1.0f,
    },
    [AQUA_REEF] = {
        .cn = "写实", .en = "REEF",
        .sprites = { "esp_neon", "esp_guppy", "esp_black", "esp_cory", "esp_shrimp",
                     "esp_hatchet", "esp_translucent", "esp_molly", "esp_puffer",
                     "esp_platy", "esp_panchax", "esp_loach", "esp_notho" },
        .count = 13, .nfish = 7,
        .speed_min = 20, .speed_max = 24, .size_min = 1.0f, .size_max = 1.0f,
    },
    [AQUA_NEON] = {
        .cn = "霓虹", .en = "NEON",
        .sprites = { "neon_large", "neon_x_tail", "neon_plume", "neon_jelly",
                     "neon_minnow", "neon_tetra", "neon_blue_dart", "neon_pink_tetra",
                     "neon_seahorse" },
        .count = 9, .nfish = 5,
        .speed_min = 20, .speed_max = 24, .size_min = 1.0f, .size_max = 1.0f,
    },
};

/* 背景缓存（PSRAM）：只在切换风格时重建 */
static uint16_t *s_bg;
static aqua_style_t s_bg_style = (aqua_style_t)-1;

const char *aqua_style_name_cn(aqua_style_t st)
{
    return (st < AQUA_STYLES) ? s_styles[st].cn : "?";
}

const char *aqua_style_name_en(aqua_style_t st)
{
    return (st < AQUA_STYLES) ? s_styles[st].en : "?";
}

/* ============================ 参数 ============================ */

#define AQUA_NVS_NS "aqua"

void aqua_params_default(aqua_style_t st, aqua_params_t *p)
{
    memset(p, 0, sizeof(*p));
    p->plants = 5;
    p->feed = 0;
    p->fishing = 3;        /* 默认开钓鱼、默认档 3（窗口 1.5s，最友好） */
    if (st >= AQUA_STYLES) {
        st = AQUA_LINE;
    }
    int n = s_styles[st].count;
    for (int i = 0; i < n && i < AQUA_MAX_KINDS; i++) {
        p->on[i] = 1;
    }
    /* 首次开局就是"选中 = 出现"：一种一条，不多不少 */
    p->count = (uint8_t)(n > AQUA_MAX_FISH ? AQUA_MAX_FISH : n);
}

static void params_key(aqua_style_t st, char *buf, size_t len)
{
    snprintf(buf, len, "p%d", (int)st);
}

void aqua_params_load(aqua_style_t st, aqua_params_t *p)
{
    aqua_params_default(st, p);
    nvs_handle_t h;
    if (nvs_open(AQUA_NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    char key[8];
    params_key(st, key, sizeof(key));
    /* 老固件存的 blob 比现在少一个字节（还没有 fishing 字段）。
     * 只认"完全等长"会把用户选好的鱼种全部重置，所以这里按实际长度前缀拷贝，
     * 缺的尾部字段用默认值补（fishing 正好是最后一个字段）。 */
    uint8_t buf[sizeof(aqua_params_t)];
    memset(buf, 0, sizeof(buf));
    size_t sz = sizeof(buf);
    if (nvs_get_blob(h, key, buf, &sz) == ESP_OK && sz >= 8 && sz <= sizeof(buf)) {
        aqua_params_t tmp;
        aqua_params_default(st, &tmp);
        memcpy(&tmp, buf, sz);
        if (sz < sizeof(tmp)) {
            tmp.fishing = 3;
        }
        *p = tmp;
    }
    nvs_close(h);
}

void aqua_params_save(aqua_style_t st, const aqua_params_t *p)
{
    nvs_handle_t h;
    if (nvs_open(AQUA_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "NVS 打不开，参数不落盘");
        return;
    }
    char key[8];
    params_key(st, key, sizeof(key));
    esp_err_t err = nvs_set_blob(h, key, p, sizeof(*p));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "参数保存失败: %s", esp_err_to_name(err));
    }
}

int aqua_style_kind_count(aqua_style_t st)
{
    return (st < AQUA_STYLES) ? s_styles[st].count : 0;
}

const char *aqua_style_kind_sprite(aqua_style_t st, int kind)
{
    if (st >= AQUA_STYLES || kind < 0 || kind >= s_styles[st].count) {
        return NULL;
    }
    return s_styles[st].sprites[kind];
}

/* ============================ 随机 ============================ */

static inline float randf(aqua_scene_t *s)
{
    s->rng = s->rng * 1664525u + 1013904223u;
    return (float)((s->rng >> 8) & 0xFFFF) / 65535.0f;
}

static inline float randr(aqua_scene_t *s, float lo, float hi)
{
    return lo + (hi - lo) * randf(s);
}

/* ============================ 背景绘制 ============================ */

static void bg_fill(uint16_t *bg, uint16_t color)
{
    const uint16_t v = to_fb(color);
    for (int i = 0; i < AQUA_PIXELS; i++) {
        bg[i] = v;
    }
}

static void bg_vgrad(uint16_t *bg, int y0, int y1, uint16_t top, uint16_t bot)
{
    if (y1 <= y0) {
        return;
    }
    for (int y = y0; y < y1; y++) {
        uint16_t c = to_fb(lerp565(top, bot, (float)(y - y0) / (float)(y1 - y0)));
        uint16_t *row = bg + (size_t)y * AQUA_W;
        for (int x = 0; x < AQUA_W; x++) {
            row[x] = c;
        }
    }
}

/* 贴图：透明键 0 跳过（植物床的上半部分是透明的，不能盖成黑色） */
static void bg_image(uint16_t *bg, const char *name, int dx, int dy)
{
    uint16_t w = 0, h = 0;
    const uint16_t *src = aqua_bg(name, &w, &h);
    if (!src) {
        return;
    }
    for (int y = 0; y < h; y++) {
        int ty = dy + y;
        if (ty < 0 || ty >= AQUA_H) {
            continue;
        }
        for (int x = 0; x < w; x++) {
            int tx = dx + x;
            if (tx < 0 || tx >= AQUA_W) {
                continue;
            }
            uint16_t v = src[(size_t)y * w + x];
            if (v) {
                bg[(size_t)ty * AQUA_W + tx] = v;
            }
        }
    }
}

/* 一条发光的水面线（三层叠加模拟辉光） */
static void bg_waterline(uint16_t *bg, int base_y, uint16_t core, uint16_t glow)
{
    for (int x = 0; x < AQUA_W; x++) {
        float u = (float)x;
        /* 三个低频分量叠加：原项目的波是缓慢起伏的，不是锯齿 */
        float w = sinf(u * 0.019f) * 4.2f + sinf(u * 0.047f + 1.7f) * 1.9f
                + sinf(u * 0.091f + 0.4f) * 0.8f;
        int y = base_y + (int)w;
        for (int d = -3; d <= 3; d++) {
            int ty = y + d;
            if (ty < 0 || ty >= AQUA_H) {
                continue;
            }
            uint16_t c;
            if (d == 0) {
                c = core;
            } else if (abs(d) == 1) {
                c = lerp565(core, glow, 0.55f);
            } else {
                c = glow;
            }
            bg[(size_t)ty * AQUA_W + x] = to_fb(c);
        }
    }
}

/* 底部砂床：一条柔和的弧形带 */
static void bg_sand(uint16_t *bg, int base_y, uint16_t near, uint16_t far_c)
{
    for (int y = base_y - 10; y < AQUA_H; y++) {
        float t = (float)(y - (base_y - 10)) / 40.0f;
        if (t > 1) t = 1;
        uint16_t c = lerp565(near, far_c, t);
        uint16_t *row = bg + (size_t)y * AQUA_W;
        for (int x = 0; x < AQUA_W; x++) {
            /* 中间略高、两侧略低的弧 */
            float arc = 8.0f * cosf(((float)x - 180.0f) / 180.0f * 1.2f);
            if (y >= base_y + (int)arc) {
                row[x] = to_fb(c);
            }
        }
    }
}

static bool build_background(aqua_scene_t *s)
{
    if (!s_bg) {
        s_bg = heap_caps_malloc((size_t)AQUA_PIXELS * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_bg) {
            s_bg = heap_caps_malloc((size_t)AQUA_PIXELS * 2, MALLOC_CAP_8BIT);
        }
        if (!s_bg) {
            ESP_LOGE(TAG, "背景缓冲分配失败（%d KB）", (int)(AQUA_PIXELS * 2 / 1024));
            return false;
        }
    }

    switch (s->style) {
    case AQUA_LINE: {
        bg_fill(s_bg, 0x0000);
        bg_waterline(s_bg, (int)s->surface_y, c565(150, 235, 220), c565(16, 56, 52));
        /* 底部细线草丛：密度跟着参数走（0 档也有 4 根，免得画面空） */
        int nline = 4 + (int)s->params.plants * 4;
        if (nline > 34) nline = 34;
        int gap = AQUA_W / nline;
        for (int i = 0; i < nline; i++) {
            int x = gap / 2 + i * gap;
            int h = 26 + ((i * 37) % 42);
            for (int k = 0; k <= h; k++) {
                float t = (float)k / (float)h;
                int y = AQUA_H - 6 - k;
                int tx = x + (int)(sinf(t * 2.2f + i) * 7.0f * t);
                uint16_t c = to_fb(lerp565(c565(20, 92, 74), c565(64, 190, 150), t));
                if (y >= 0 && y < AQUA_H && tx >= 0 && tx < AQUA_W) {
                    s_bg[(size_t)y * AQUA_W + tx] = c;
                }
            }
        }
        break;
    }
    case AQUA_PIXEL: {
        bg_vgrad(s_bg, 0, AQUA_H, c565(10, 34, 62), c565(3, 10, 24));
        bg_waterline(s_bg, (int)s->surface_y - 4, c565(120, 200, 240), c565(12, 40, 78));
        /* 植物床放大到 540 宽、贴底：透明上半部分不覆盖渐变 */
        bg_image(s_bg, "bed6", -90, AQUA_H - 203);
        break;
    }
    case AQUA_REEF: {
        bg_fill(s_bg, 0x0000);
        /* 写实场景 576x278 居中偏下：上方保留深水黑，与照片顶部的暗部衔接 */
        bg_image(s_bg, "scene6", -108, 74);
        break;
    }
    case AQUA_NEON:
    default: {
        bg_vgrad(s_bg, 0, AQUA_H, c565(7, 30, 62), c565(1, 7, 20));
        bg_waterline(s_bg, (int)s->surface_y, c565(120, 198, 226), c565(18, 52, 92));
        bg_sand(s_bg, (int)s->sand_y - 6, c565(112, 90, 66), c565(26, 20, 15));
        {
            /* 簇数跟参数走；位置不等距，中间留空给鱼 */
            static const char *const sets[] = {
                "plant_kelp1", "plant_coral1", "plant_kelp0", "plant_coral0", "plant_weed1",
            };
            static const int xs[] = { 24, 82, 292, 340, 176, 128 };
            static const int dy[] = { 0, 8, 4, 10, 16, 12 };
            int n = s->params.plants;
            if (n > 6) n = 6;
            for (int i = 0; i < n; i++) {
                const aqua_spr_t *sp = aqua_spr(sets[i % 5]);
                if (!sp) continue;
                int y = (int)s->sand_y + 8 - sp->hdr->h / 2 + dy[i];
                aqua_blit(s_bg, AQUA_W, AQUA_H, sp, 0, xs[i], y);
            }
        }
        break;
    }
    }

    return true;
}

/* ============================ 鱼群 ============================ */

static void fish_retarget(aqua_scene_t *s, aqua_fish_t *f)
{
    /* 换目标时优先**沿当前朝向**再偏 ±70°：全随机换点会让鱼"急停-掉头"
     * （实测 45ms 内 vx 从 +11 掉到 -3），看起来就是一顿一顿地跳。
     * 每 6 次里留 2 次全随机，保证不会一直绕同一个方向转圈。 */
    float heading;
    if (f->vx * f->vx + f->vy * f->vy > 4.0f) {
        heading = atan2f(f->vy, f->vx);
    } else {
        heading = (f->facing >= 0) ? 0.0f : 3.14159265f;
    }

    /* 目标点必须离当前位置足够远，否则鱼会原地打转、挤成一团 */
    for (int tries = 0; tries < 6; tries++) {
        float a;
        if (tries < 4) {
            a = heading + randr(s, -1.22f, 1.22f);
        } else {
            a = randf(s) * 6.28318f;
        }
        float r = sqrtf(randf(s)) * 0.92f;
        float tx = 180.0f + cosf(a) * 148.0f * r;
        float ty = 182.0f + sinf(a) * 124.0f * r;
        float dx = tx - f->x;
        float dy = ty - f->y;
        if (dx * dx + dy * dy > 90.0f * 90.0f || tries == 5) {
            f->tx = tx;
            f->ty = ty;
            break;
        }
    }
    f->retarget = randr(s, 3.0f, 7.0f);
}

/* 池子：当前画风里被选中的物种下标（风格内顺序）。全关时保底 0 号——
 * 空缸没有可看的东西，也让面板有个可点的状态。 */
static int build_pool(const aqua_params_t *p, aqua_style_t st, uint8_t *pool)
{
    const style_def_t *def = &s_styles[st];
    int np = 0;
    for (int k = 0; k < def->count && k < AQUA_MAX_KINDS; k++) {
        if (p->on[k]) {
            pool[np++] = (uint8_t)k;
        }
    }
    if (np == 0) {
        pool[np++] = 0;
    }
    return np;
}

/* 缸里该有几条鱼。**选中即出现**：条数不得少于选中的种类数，否则面板上
 * 打了勾的鱼永远进不了缸（这正是"实际显示的鱼和选中显示的对不上"的来源）。 */
static int count_for_pool(const aqua_params_t *p, int np)
{
    int n = p->count;
    if (n < np) {
        n = np;
    }
    if (n > AQUA_MAX_FISH) {
        n = AQUA_MAX_FISH;
    }
    if (n < 1) {
        n = 1;
    }
    return n;
}

/* 身体半径 ≈ 0.36 × 短边：精灵四周有大量透明留白（霓虹大鱼 110×74 的鱼身
 * 只有 ~50px 高），按半宽算间距会让整个缸处于永久互推状态。 */
static uint8_t body_radius(const aqua_spr_t *sp)
{
    if (!sp) {
        return 20;
    }
    float r = 0.36f * (float)(sp->hdr->w < sp->hdr->h ? sp->hdr->w : sp->hdr->h);
    if (r < 10.0f) r = 10.0f;
    if (r > 30.0f) r = 30.0f;
    return (uint8_t)r;
}

/* 换物种：身体半径跟着换（避让用它） */
static void fish_set_kind(aqua_scene_t *s, aqua_fish_t *f, int kind)
{
    f->kind = (int8_t)kind;
    f->radius = body_radius(aqua_spr(s_styles[s->style].sprites[kind]));
}

/* 造一条新鱼（位置在椭圆内随机） */
static void fish_init(aqua_scene_t *s, aqua_fish_t *f, int kind)
{
    const style_def_t *def = &s_styles[s->style];
    memset(f, 0, sizeof(*f));
    fish_set_kind(s, f, kind);
    f->speed = randr(s, def->speed_min, def->speed_max);
    f->size = randr(s, def->size_min, def->size_max);
    f->pose = (uint16_t)(randf(s) * 4096.0f);
    f->pose_tick = 0;
    f->facing = randf(s) > 0.5f ? 1 : -1;
    f->food = -1;
    float a = randf(s) * 6.28318f;
    float r = sqrtf(randf(s)) * 0.8f;
    f->x = 180.0f + cosf(a) * 150.0f * r;
    f->y = 180.0f + sinf(a) * 128.0f * r;
    f->vx = f->facing * f->speed;
    f->vy = 0;
    fish_retarget(s, f);
}

/* 从屏幕外游进来：起点在画面左右边缘之外 70px，径直游向缸里。
 * 这期间 entering=1，跳过椭圆边界反弹（否则第一帧就被弹回屏幕外）。 */
static void fish_spawn_edge(aqua_scene_t *s, aqua_fish_t *f, int kind, int8_t side)
{
    const style_def_t *def = &s_styles[s->style];
    memset(f, 0, sizeof(*f));
    fish_set_kind(s, f, kind);
    f->speed = randr(s, def->speed_min, def->speed_max);
    f->size = randr(s, def->size_min, def->size_max);
    f->pose = (uint16_t)(randf(s) * 4096.0f);
    f->facing = side;                      /* +1 = 朝右游（从左边缘进） */
    f->food = -1;
    f->y = randr(s, 132.0f, 234.0f);       /* 圆屏中段，进出时都在可见区 */
    f->x = (side > 0) ? -70.0f : (float)(AQUA_W + 70);
    f->vx = (float)side * f->speed * 1.5f; /* 比巡游快一点，像"赶回来" */
    f->vy = 0.0f;
    f->entering = 1;
    f->tx = 180.0f + randr(s, -70.0f, 70.0f);
    f->ty = f->y + randr(s, -26.0f, 26.0f);
    f->retarget = 2.5f;
}

/* 打一行"缸里到底是谁"的日志：验证选中的物种真的进去了 */
static void log_fish(const aqua_scene_t *s, int np, const char *what)
{
    char kb[80];
    int off = 0;
    for (int i = 0; i < s->nfish && off < (int)sizeof(kb) - 5; i++) {
        off += snprintf(kb + off, sizeof(kb) - (size_t)off, "%s%d",
                        i ? "," : "", (int)s->fish[i].kind);
    }
    ESP_LOGI(TAG, "%s n=%d pool=%d pend=%d kinds=%s", what, s->nfish, np, s->nret, kb);
}

static void scene_spawn(aqua_scene_t *s)
{
    uint8_t pool[AQUA_MAX_KINDS];
    int np = build_pool(&s->params, s->style, pool);

    /* 打乱池子。按面板顺序严格轮转会有两个后果：
     *   ① 条数 < 种类数时永远只出现"前 N 种"，面板上后面那些选中的鱼永远进不了缸；
     *   ② 关掉 0 号会让后面每种都往前挪一位，看起来像整缸换了一批鱼。 */
    for (int i = np - 1; i > 0; i--) {
        int j = (int)(randf(s) * (float)(i + 1));
        if (j < 0) j = 0;
        if (j > i) j = i;
        uint8_t t = pool[i];
        pool[i] = pool[j];
        pool[j] = t;
    }

    int n = count_for_pool(&s->params, np);
    s->nfish = n;
    for (int i = 0; i < n; i++) {
        fish_init(s, &s->fish[i], pool[i % np]);
    }

    log_fish(s, np, "spawn");
}

bool aqua_scene_catch(aqua_scene_t *s, int idx)
{
    if (idx < 0 || idx >= s->nfish) {
        return false;
    }
    const int kind = s->fish[idx].kind;

    /* 从鱼群里摘掉这一条：后面的整体前移，nfish 减一。
     * 调用方（钓鱼层）必须同时把 hooked 置 -1 —— 下标已经变了。 */
    s->fish[idx].in_hand = 0;
    for (int i = idx; i + 1 < s->nfish; i++) {
        s->fish[i] = s->fish[i + 1];
    }
    s->nfish--;

    if (kind >= 0 && kind < AQUA_MAX_KINDS && s->nret < AQUA_MAX_FISH) {
        const int8_t side = randf(s) > 0.5f ? 1 : -1;
        s->ret[s->nret].kind = (int8_t)kind;
        s->ret[s->nret].side = side;
        s->ret[s->nret].at = s->time + AQUA_RETURN_DELAY;
        s->nret++;
        ESP_LOGI(TAG, "catch idx=%d kind=%d -> n=%d, back in %.0fs (%s edge)",
                 idx, kind, s->nfish, AQUA_RETURN_DELAY, side > 0 ? "left" : "right");
    } else {
        ESP_LOGW(TAG, "catch idx=%d kind=%d -> n=%d, no return slot",
                 idx, kind, s->nfish);
    }
    return true;
}

bool aqua_scene_init(aqua_scene_t *s, aqua_style_t style)
{
    if (!aqua_assets_init()) {
        return false;
    }
    if (style >= AQUA_STYLES) {
        style = AQUA_LINE;
    }
    memset(s, 0, sizeof(*s));
    s->style = style;
    /* 每次开机换一批随机数：固定种子会让每次启动的鱼群分布一模一样 */
    s->rng = esp_random() | 1u;
    s->time = 0;
    s->surface_y = 62.0f;
    s->sand_y = 300.0f;
    s->last_feed = -99;
    aqua_params_load(style, &s->params);
    scene_spawn(s);

    for (int i = 0; i < 18; i++) {
        s->bubble[i].x = randr(s, 20, 340);
        s->bubble[i].y = randr(s, 80, 340);
        s->bubble[i].vy = randr(s, 8, 22);
        s->bubble[i].phase = randf(s);
        s->bubble[i].size = randr(s, 1.5f, 3.5f);
        s->bubble[i].alive = true;
    }

    s_bg_style = (aqua_style_t)-1;
    if (!build_background(s)) {
        return false;
    }
    s_bg_style = style;
    return true;
}

/* 等待中的鱼到点了就从屏幕边缘游回来。
 * 到点时如果那种鱼已经被面板取消选中，就直接作废（保持「选中即出现」的规则）。 */
static void returns_step(aqua_scene_t *s)
{
    for (int i = 0; i < s->nret;) {
        if (s->time < s->ret[i].at) {
            i++;
            continue;
        }
        const int kind = s->ret[i].kind;
        const int8_t side = s->ret[i].side;
        s->ret[i] = s->ret[s->nret - 1];   /* 队尾补位，不搬整段 */
        s->nret--;

        if (kind < 0 || kind >= AQUA_MAX_KINDS || !s->params.on[kind]) {
            ESP_LOGI(TAG, "return kind=%d dropped (unselected)", kind);
            continue;
        }
        if (s->nfish >= AQUA_MAX_FISH) {
            ESP_LOGW(TAG, "return kind=%d dropped (tank full)", kind);
            continue;
        }
        fish_spawn_edge(s, &s->fish[s->nfish], kind, side);
        s->nfish++;
        ESP_LOGI(TAG, "return kind=%d from %s n=%d (%.0f,%.0f)", kind,
                 side > 0 ? "left" : "right", s->nfish,
                 s->fish[s->nfish - 1].x, s->fish[s->nfish - 1].y);
    }
}

/* 面板改了选中鱼种：等待回来的鱼如果已经被取消选中，就不该再回来 */
static void returns_prune(aqua_scene_t *s)
{
    int w = 0;
    for (int i = 0; i < s->nret; i++) {
        const int k = s->ret[i].kind;
        if (k >= 0 && k < AQUA_MAX_KINDS && s->params.on[k]) {
            s->ret[w++] = s->ret[i];
        }
    }
    s->nret = w;
}

/* 参数改了之后就地生效：重排鱼群 + 重画背景，不重建整个场景 */
void aqua_scene_apply(aqua_scene_t *s)
{
    uint8_t pool[AQUA_MAX_KINDS];
    const int np = build_pool(&s->params, s->style, pool);

    returns_prune(s);

    /* 就地改，不整缸重生：整缸重生会把所有鱼瞬移到新的随机位置——
     * 面板上每点一下格子，整缸鱼就集体跳一次，比"选错鱼"更刺眼。 */
    for (int i = 0; i < s->nfish; i++) {
        const int k = s->fish[i].kind;
        if (k < 0 || k >= AQUA_MAX_KINDS || !s->params.on[k]) {
            s->fish[i].kind = -1;              /* 待重新分配 */
        }
    }

    /* 等着游回来的鱼也占着缸里的"名额"：面板改参数时不能把它们立刻补回来 */
    int n = count_for_pool(&s->params, np) - s->nret;
    if (n < 0) {
        n = 0;
    }
    while (s->nfish < n) {
        fish_init(s, &s->fish[s->nfish], pool[s->nfish % np]);
        s->nfish++;
    }
    if (s->nfish > n) {
        s->nfish = n;                          /* 只砍尾巴，其他鱼原地不动 */
    }

    bool used[AQUA_MAX_KINDS] = { 0 };
    for (int i = 0; i < s->nfish; i++) {
        if (s->fish[i].kind >= 0) {
            used[s->fish[i].kind] = true;
        }
    }

    /* 空位优先补"还没出现的物种"，保证新选中一种鱼立刻能看到 */
    int cursor = 0;
    for (int i = 0; i < s->nfish; i++) {
        if (s->fish[i].kind >= 0) {
            continue;
        }
        int pick = -1;
        for (int k = 0; k < np; k++) {
            if (!used[pool[k]]) {
                pick = pool[k];
                break;
            }
        }
        if (pick < 0) {
            pick = pool[cursor++ % np];
        }
        used[pick] = true;
        fish_set_kind(s, &s->fish[i], pick);
    }

    /* 条数 >= 种类数 时，把重复的换成缺席的：面板上打了勾就一定会出现 */
    if (s->nfish >= np) {
        for (int k = 0; k < np; k++) {
            if (used[pool[k]]) {
                continue;
            }
            for (int i = 0; i < s->nfish; i++) {
                int dup = 0;
                for (int j = 0; j < s->nfish; j++) {
                    if (s->fish[j].kind == s->fish[i].kind) {
                        dup++;
                    }
                }
                if (dup >= 2) {
                    fish_set_kind(s, &s->fish[i], pool[k]);
                    used[pool[k]] = true;
                    break;
                }
            }
        }
    }

    build_background(s);
    s_bg_style = s->style;
    log_fish(s, np, "apply");
}

int aqua_scene_feed(aqua_scene_t *s, int x, int y)
{
    (void)y;
    if (x < 24) x = 24;
    if (x > AQUA_W - 24) x = AQUA_W - 24;
    int made = 0;
    for (int i = 0; i < AQUA_MAX_FOOD && made < 6; i++) {
        if (s->food[i].alive) {
            continue;
        }
        aqua_food_t *p = &s->food[i];
        p->x = (float)x + randr(s, -16, 16);
        p->y = s->surface_y + randr(s, -4, 4);
        p->vy = randr(s, 22, 34);
        p->sway = randf(s) * 6.28f;
        p->life = 14.0f;
        p->alive = true;
        made++;
    }
    if (made > 0) {
        s->feeds++;
        s->last_feed = s->time;
        s->feed_x = (float)x;
        s->fullness = fminf(1.0f, s->fullness + 0.16f * (float)made);
    }
    return made;
}

float aqua_scene_fullness(const aqua_scene_t *s)
{
    return s->fullness;
}

/* ============================ 推进 ============================ */

void aqua_scene_step(aqua_scene_t *s, float dt)
{
    if (dt > 0.1f) {
        dt = 0.1f;
    }
    s->time += dt;
    s->fullness = fmaxf(0.0f, s->fullness - dt * 0.0045f);

    /* 被钓走的鱼到点从屏幕边缘游回来（和上游一致） */
    if (s->nret > 0) {
        returns_step(s);
    }

    /* 自动投喂：0=关，1/2/3 = 30/90/300 秒一把；钓鱼时停（饵会被鱼抢走，且和鱼钩抢目标） */
    if (s->params.feed > 0 && s->params.fishing == 0) {
        static const float iv[] = { 0.0f, 30.0f, 90.0f, 300.0f };
        int idx = s->params.feed > 3 ? 3 : s->params.feed;
        if (s->time - s->last_feed >= iv[idx]) {
            int fx = 90 + (int)(randf(s) * 180.0f);
            (void)aqua_scene_feed(s, fx, 0);
        }
    }

    /* 饵：下沉 + 轻微横摆，超时消失 */
    for (int i = 0; i < AQUA_MAX_FOOD; i++) {
        aqua_food_t *p = &s->food[i];
        if (!p->alive) {
            continue;
        }
        p->life -= dt;
        p->vy += 6.0f * dt;
        if (p->vy > 40.0f) p->vy = 40.0f;
        p->y += p->vy * dt;
        p->x += sinf(s->time * 1.7f + p->sway) * 4.0f * dt;
        if (p->life <= 0 || p->y > s->sand_y + 8) {
            p->alive = false;
        }
    }

    /* 鱼 */
    for (int i = 0; i < s->nfish; i++) {
        aqua_fish_t *f = &s->fish[i];

        if (f->in_hand) {
            /* 被钓着：坐标由钓鱼层每帧写入，这里只推进姿态（尾巴还在摆） */
            if (++f->pose_tick >= 1) {
                f->pose_tick = 0;
                f->pose++;
            }
            continue;
        }

        /* 找最近的饵 */
        int best = -1;
        float bestd = 1e9f;
        for (int k = 0; k < AQUA_MAX_FOOD; k++) {
            if (!s->food[k].alive) {
                continue;
            }
            float dx = s->food[k].x - f->x;
            float dy = s->food[k].y - f->y;
            float d = dx * dx + dy * dy;
            if (d < bestd) {
                bestd = d;
                best = k;
            }
        }
        f->food = best;

        float tx, ty, speed;
        if (best >= 0 && bestd < 150.0f * 150.0f) {
            tx = s->food[best].x;
            ty = s->food[best].y;
            speed = f->speed * 2.1f;
        } else {
            f->retarget -= dt;
            if (f->retarget <= 0) {
                fish_retarget(s, f);
            }
            tx = f->tx;
            ty = f->ty;
            speed = f->speed;
        }

        float dx = tx - f->x;
        float dy = ty - f->y;
        float d = sqrtf(dx * dx + dy * dy) + 0.001f;
        float wx = dx / d * speed;
        float wy = dy / d * speed;

        /* 鱼间避让：把斥力**叠加到期望速度**，再归一化到 [0.6, 1.6]×speed。
         * 绝不能直接改坐标（那是逐帧瞬移 = 视觉"一跳一跳"），也不能让斥力
         * 抵消转向加速度——实测那样鱼会被挤成 0~3px/s 原地爬。
         * 给速度下限，保证鱼永远在走，只是绕开。 */
        float sx = 0.0f, sy = 0.0f;
        for (int k = 0; k < s->nfish; k++) {
            if (k == i) {
                continue;
            }
            const aqua_fish_t *o = &s->fish[k];
            float ox = f->x - o->x;
            float oy = f->y - o->y;
            float od2 = ox * ox + oy * oy;
            const float want = (float)f->radius + (float)o->radius + 10.0f;
            if (od2 < want * want && od2 > 0.01f) {
                float od = sqrtf(od2);
                float w = 1.0f - od / want;          /* 重叠越深，斥力越大 */
                sx += ox / od * w * 34.0f;           /* px/s 量级 */
                sy += oy / od * w * 34.0f;
            }
        }
        wx += sx;
        wy += sy;

        float wl = sqrtf(wx * wx + wy * wy);
        const float lo = speed * 0.6f, hi = speed * 1.6f;
        if (wl < 0.001f) {
            wx = dx / d * speed;
            wy = dy / d * speed;
        } else if (wl > hi) {
            wx = wx / wl * hi;
            wy = wy / wl * hi;
        } else if (wl < lo) {
            wx = wx / wl * lo;                       /* 下限：不被同伴按住 */
            wy = wy / wl * lo;
        }

        /* 转向平滑：加速度受限，避免瞬间掉头 */
        float ax = (wx - f->vx) * 3.2f;
        float ay = (wy - f->vy) * 3.2f;
        f->vx += ax * dt;
        f->vy += ay * dt;

        /* 限速：上限要留出避让的 1.6× 余量，否则上面那段归一化等于没做 */
        float sp = sqrtf(f->vx * f->vx + f->vy * f->vy);
        float lim = speed * 1.7f + 4.0f;
        if (sp > lim && sp > 0.001f) {
            f->vx = f->vx / sp * lim;
            f->vy = f->vy / sp * lim;
        }

        f->x += f->vx * dt;
        f->y += f->vy * dt;

        /* 椭圆边界反弹。刚游回来的鱼还在屏幕外，这一帧 rr 必然 >1，
         * 弹一下就会被弹回屏幕外 —— 所以它先只做"进场判定"。 */
        const float cx = 180.0f, cy = 182.0f, rx = 152.0f, ry = 126.0f;
        float ex = (f->x - cx) / rx;
        float ey = (f->y - cy) / ry;
        float rr = ex * ex + ey * ey;
        if (f->entering) {
            if (rr < 0.90f) {
                f->entering = 0;        /* 已进到可游动区，恢复正常巡游 */
                f->retarget = 0.0f;
                ESP_LOGI(TAG, "enter done kind=%d at (%.0f,%.0f)", f->kind, f->x, f->y);
            }
        } else if (rr > 1.0f) {
            float k = 1.0f / sqrtf(rr);
            f->x = cx + (f->x - cx) * k;
            f->y = cy + (f->y - cy) * k;
            /* 沿法线反射速度 */
            float nx = (f->x - cx) / (rx * rx);
            float ny = (f->y - cy) / (ry * ry);
            float nl = sqrtf(nx * nx + ny * ny) + 0.0001f;
            nx /= nl;
            ny /= nl;
            float dot = f->vx * nx + f->vy * ny;
            if (dot > 0) {
                f->vx -= 2.0f * dot * nx;
                f->vy -= 2.0f * dot * ny;
            }
            fish_retarget(s, f);
        }

        /* 朝向：有横向速度就翻面 */
        if (f->vx > 3.0f) {
            f->facing = 1;
        } else if (f->vx < -3.0f) {
            f->facing = -1;
        }

        /* 摆尾相位：饵在附近时摆得更急 */
        /* 姿态每 2 个**显示帧**换一次（≈11 姿态/秒）。以前按时间连续推进，
         * PIXEL 是 16 帧 ⇒ 约 15 姿态/秒，与 22fps 不整除（比值 1.47），
         * 姿态被采样成 1,2,1,1,2 帧一拍，肉眼就是"跳帧"。
         * 追饵时摆尾加快到 1 帧一换。 */
        if (++f->pose_tick >= (best >= 0 ? 1u : 2u)) {
            f->pose_tick = 0;
            f->pose++;
        }

        /* 吃饵 */
        if (best >= 0) {
            float px = s->food[best].x;
            float py = s->food[best].y;
            if ((px - f->x) * (px - f->x) + (py - f->y) * (py - f->y) < 16.0f * 16.0f) {
                s->food[best].alive = false;
                f->eat_flash = 0.35f;
                f->retarget = 0.1f;
            }
        }
        if (f->eat_flash > 0) {
            f->eat_flash -= dt;
        }
    }

    /* 鱼间避让已经在上面按鱼逐个做完了（斥力叠加进期望速度）。
     * 这里不再有独立的"推开"回合：任何直接改 x/y 的避让都会变成逐帧瞬移。 */

    /* 气泡 */
    for (int i = 0; i < 18; i++) {
        aqua_bubble_t *b = &s->bubble[i];
        if (!b->alive) {
            continue;
        }
        b->y -= b->vy * dt;
        b->x += sinf(s->time * 1.3f + b->phase) * 5.0f * dt;
        if (b->y < s->surface_y + 4) {
            b->y = s->sand_y - randr(s, 0, 20);
            b->x = randr(s, 30, 330);
        }
    }
}

/* ============================ 绘制 ============================ */

static int fish_sort_key(const void *a, const void *b)
{
    const aqua_fish_t *fa = *(const aqua_fish_t *const *)a;
    const aqua_fish_t *fb = *(const aqua_fish_t *const *)b;
    return (fa->y > fb->y) - (fa->y < fb->y);
}

static void draw_bubble(uint16_t *fb, float x, float y, float size)
{
    int ix = (int)x;
    int iy = (int)y;
    int r = (int)(size + 0.5f);
    uint16_t ring = to_fb(c565(180, 235, 255));
    uint16_t core = to_fb(c565(70, 130, 170));
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 > r * r) {
                continue;
            }
            int px = ix + dx, py = iy + dy;
            if (px < 0 || px >= AQUA_W || py < 0 || py >= AQUA_H) {
                continue;
            }
            if (d2 >= (r - 1) * (r - 1)) {
                fb[(size_t)py * AQUA_W + px] = ring;
            } else if (r > 2) {
                fb[(size_t)py * AQUA_W + px] = core;
            }
        }
    }
}

static void draw_food(uint16_t *fb, const aqua_food_t *p)
{
    int x = (int)p->x, y = (int)p->y;
    uint16_t c = to_fb(c565(255, 236, 150));
    uint16_t halo = to_fb(c565(150, 120, 48));
    /* 5x5 的圆点：3x3 在 360 屏上被 JPEG/压缩糊掉，喂食看不见反馈 */
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 > 5) {
                continue;
            }
            int px = x + dx, py = y + dy;
            if (px < 0 || px >= AQUA_W || py < 0 || py >= AQUA_H) {
                continue;
            }
            fb[(size_t)py * AQUA_W + px] = (d2 <= 1) ? c : halo;
        }
    }
}

void aqua_scene_draw(aqua_scene_t *s, uint16_t *fb)
{
    if (!fb) {
        return;
    }
    if (s_bg_style != s->style) {
        build_background(s);
        s_bg_style = s->style;
    }

    if (s_bg) {
        memcpy(fb, s_bg, (size_t)AQUA_PIXELS * sizeof(uint16_t));
    } else {
        memset(fb, 0, (size_t)AQUA_PIXELS * sizeof(uint16_t));
    }

    const style_def_t *def = &s_styles[s->style];

    /* 气泡（鱼后面） */
    if (s->style != AQUA_REEF) {
        for (int i = 0; i < 18; i++) {
            if (s->bubble[i].alive) {
                draw_bubble(fb, s->bubble[i].x, s->bubble[i].y, s->bubble[i].size);
            }
        }
    }

    /* 饵 */
    for (int i = 0; i < AQUA_MAX_FOOD; i++) {
        if (s->food[i].alive) {
            draw_food(fb, &s->food[i]);
        }
    }

    /* 鱼：按 y 排序，靠后的先画 */
    const aqua_fish_t *order[AQUA_MAX_FISH];
    for (int i = 0; i < s->nfish; i++) {
        order[i] = &s->fish[i];
    }
    qsort(order, (size_t)s->nfish, sizeof(order[0]), fish_sort_key);

    for (int i = 0; i < s->nfish; i++) {
        const aqua_fish_t *f = order[i];
        if (f->kind < 0 || f->kind >= def->count) {
            continue;          /* -1 = 正在重新分配物种，这一帧先不画 */
        }
        if (f->in_hand) {
            continue;          /* 被钓着：由 aqua_fishing_draw 画在手的/空中的位置 */
        }
        const aqua_spr_t *sp = aqua_spr(def->sprites[f->kind]);
        if (!sp) {
            continue;
        }
        const int nf = sp->hdr->nframes;
        const int left_n = sp->hdr->total - nf;
        int frame = (nf > 0) ? (int)(f->pose % (uint16_t)nf) : 0;
        if (f->facing < 0 && left_n > 0) {
            frame = nf + (frame % left_n);
        }
        aqua_blit(fb, AQUA_W, AQUA_H, sp, frame, (int)(f->x + 0.5f), (int)(f->y + 0.5f));

        /* 刚吃完的一圈微光：投喂有即时反馈 */
        if (f->eat_flash > 0) {
            int r = (int)(18.0f * (0.35f - f->eat_flash) / 0.35f) + 10;
            uint16_t c = to_fb(c565(255, 240, 190));
            for (int a = 0; a < 24; a++) {
                float ang = (float)a / 24.0f * 6.28318f;
                int px = (int)(f->x + cosf(ang) * r);
                int py = (int)(f->y + sinf(ang) * r);
                if (px >= 0 && px < AQUA_W && py >= 0 && py < AQUA_H) {
                    fb[(size_t)py * AQUA_W + px] = c;
                }
            }
        }
    }

    /* 投喂后的水面涟漪 */
    float since = s->time - s->last_feed;
    if (since >= 0 && since < 0.9f) {
        int r = (int)(since * 120.0f);
        uint16_t c = to_fb(c565(210, 250, 255));
        for (int a = 0; a < 64; a++) {
            float ang = (float)a / 64.0f * 6.28318f;
            int px = (int)(s->feed_x + cosf(ang) * r * 0.55f);
            int py = (int)(s->surface_y + sinf(ang) * r * 0.09f);
            if (px >= 0 && px < AQUA_W && py >= 0 && py < AQUA_H) {
                fb[(size_t)py * AQUA_W + px] = c;
            }
        }
    }
}
