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
 * aqua_assets.c —— 赛博鱼缸资源包解析与 blit
 */

#include "aqua_assets.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "esp_log.h"

static const char *TAG = "aqua_assets";

/* EMBED_FILES 生成的符号（文件名里的点号变成下划线） */
extern const uint8_t sprites_bin_start[] asm("_binary_sprites_bin_start");
extern const uint8_t sprites_bin_end[]   asm("_binary_sprites_bin_end");
extern const uint8_t backdrops_bin_start[] asm("_binary_backdrops_bin_start");
extern const uint8_t backdrops_bin_end[]   asm("_binary_backdrops_bin_end");

static const aqua_spr_hdr_t *s_sprs;
static aqua_spr_t *s_list;      /* 每个名字一条稳定记录，指针可长期持有 */
static int  s_spr_count;
static const uint8_t *s_spr_data;

static const aqua_bg_hdr_t *s_bgs;
static int  s_bg_count;
static const uint8_t *s_bg_data;

/* 名字在包里是定长 20 字节（\0 填充），strncmp 到 20 即可精确匹配 */

bool aqua_assets_init(void)
{
    if (s_sprs) {
        return true;
    }

    const size_t spr_len = (size_t)(sprites_bin_end - sprites_bin_start);
    const size_t bg_len  = (size_t)(backdrops_bin_end - backdrops_bin_start);

    if (spr_len < 8 || memcmp(sprites_bin_start, "SAPK", 4) != 0) {
        ESP_LOGE(TAG, "sprites.bin 魔数不符（len=%u）", (unsigned)spr_len);
        return false;
    }
    uint16_t ver = (uint16_t)(sprites_bin_start[4] | (sprites_bin_start[5] << 8));
    s_spr_count = (int)(sprites_bin_start[6] | (sprites_bin_start[7] << 8));
    if (ver != 1 || s_spr_count <= 0) {
        ESP_LOGE(TAG, "sprites.bin 版本/条目异常 ver=%u n=%d", ver, s_spr_count);
        return false;
    }
    s_sprs = (const aqua_spr_hdr_t *)(sprites_bin_start + 8);
    s_spr_data = sprites_bin_start + 8 + (size_t)s_spr_count * sizeof(aqua_spr_hdr_t);
    if (s_spr_data > sprites_bin_end) {
        ESP_LOGE(TAG, "sprites.bin 索引越界");
        return false;
    }

    /* 每条记录独立存放：调用方常同时持有两条鱼/两种装饰的指针，
     * 若共用一个 static 返回槽，第二次查找会静默改掉第一个。 */
    s_list = calloc((size_t)s_spr_count, sizeof(aqua_spr_t));
    if (!s_list) {
        ESP_LOGE(TAG, "精灵索引表内存不足");
        return false;
    }
    for (int i = 0; i < s_spr_count; i++) {
        s_list[i].hdr = &s_sprs[i];
        s_list[i].frames = (const uint16_t *)(s_spr_data + s_sprs[i].offset);
    }

    if (bg_len >= 6 && memcmp(backdrops_bin_start, "SBGP", 4) == 0) {
        s_bg_count = (int)(backdrops_bin_start[4] | (backdrops_bin_start[5] << 8));
        s_bgs = (const aqua_bg_hdr_t *)(backdrops_bin_start + 6);
        s_bg_data = backdrops_bin_start + 6 + (size_t)s_bg_count * sizeof(aqua_bg_hdr_t);
        if (s_bg_data > backdrops_bin_end) {
            ESP_LOGE(TAG, "backdrops.bin 索引越界");
            return false;
        }
    }

    ESP_LOGI(TAG, "资源就绪：%d 个精灵 / %d 张背景，共 %u KB",
             s_spr_count, s_bg_count, (unsigned)((spr_len + bg_len) / 1024));
    return true;
}

/* 索引表是常量，按名字线性查（调用方在初始化时取一次指针缓存，不进每帧路径） */
const aqua_spr_t *aqua_spr(const char *name)
{
    if (!s_list) {
        return NULL;
    }
    for (int i = 0; i < s_spr_count; i++) {
        if (strncmp(s_sprs[i].name, name, sizeof(s_sprs[i].name)) == 0) {
            return &s_list[i];
        }
    }
    ESP_LOGW(TAG, "找不到精灵 %s", name);
    return NULL;
}

const uint16_t *aqua_bg(const char *name, uint16_t *w, uint16_t *h)
{
    if (!s_bgs) {
        return NULL;
    }
    for (int i = 0; i < s_bg_count; i++) {
        if (strncmp(s_bgs[i].name, name, sizeof(s_bgs[i].name)) == 0) {
            if (w) *w = s_bgs[i].w;
            if (h) *h = s_bgs[i].h;
            return (const uint16_t *)(s_bg_data + s_bgs[i].offset);
        }
    }
    ESP_LOGW(TAG, "找不到背景 %s", name);
    return NULL;
}

void aqua_blit(uint16_t *fb, int fbw, int fbh, const aqua_spr_t *s, int frame, int cx, int cy)
{
    if (!s || fb == NULL) {
        return;
    }
    const int total = s->hdr->total;
    if (frame < 0 || frame >= total) {
        frame %= total;
        if (frame < 0) frame += total;
    }
    const int w = s->hdr->w;
    const int h = s->hdr->h;
    const uint16_t *src = s->frames + (size_t)frame * w * h;

    int x0 = cx - (w >> 1);
    int y0 = cy - (h >> 1);
    int sx = 0, sy = 0;
    int x1 = x0 + w;
    int y1 = y0 + h;

    if (x0 < 0) { sx = -x0; x0 = 0; }
    if (y0 < 0) { sy = -y0; y0 = 0; }
    if (x1 > fbw) x1 = fbw;
    if (y1 > fbh) y1 = fbh;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    for (int y = y0; y < y1; y++) {
        const uint16_t *sr = src + (size_t)(y - y0 + sy) * w + sx;
        uint16_t *dr = fb + (size_t)y * fbw + x0;
        const int n = x1 - x0;
        /* 整行都没有透明像素时直接搬运（大多数鱼身中段如此） */
        int opaque = 1;
        for (int i = 0; i < n; i++) {
            if (sr[i] == 0) { opaque = 0; break; }
        }
        if (opaque) {
            memcpy(dr, sr, (size_t)n * sizeof(uint16_t));
        } else {
            for (int i = 0; i < n; i++) {
                uint16_t v = sr[i];
                if (v) {
                    dr[i] = v;
                }
            }
        }
    }
}

void aqua_blit_at(uint16_t *fb, int fbw, int fbh, const aqua_spr_t *s, int frame, int x, int y)
{
    aqua_blit(fb, fbw, fbh, s, frame, x + (s ? s->hdr->w / 2 : 0), y + (s ? s->hdr->h / 2 : 0));
}

bool aqua_spr_dsc(const aqua_spr_t *s, int frame, lv_img_dsc_t *dsc)
{
    if (!s || !dsc) {
        return false;
    }
    if (frame < 0 || frame >= s->hdr->total) {
        frame = 0;
    }
    const int w = s->hdr->w;
    const int h = s->hdr->h;
    memset(dsc, 0, sizeof(*dsc));
    dsc->header.cf = LV_IMG_CF_TRUE_COLOR;
    dsc->header.w = (uint32_t)w;
    dsc->header.h = (uint32_t)h;
    dsc->data_size = (uint32_t)w * (uint32_t)h * 2u;
    dsc->data = (const uint8_t *)(s->frames + (size_t)frame * w * h);
    return true;
}

/* 带缩放的 blit（最近邻）：钓鱼时鱼被拉出水面、飞向顶部计数板时会缩小。
 * 只在这条路径上用，区域小，不值得为它上插值。
 * scale = 1.0 时退化成 aqua_blit。 */
void aqua_blit_scaled(uint16_t *fb, int fbw, int fbh, const aqua_spr_t *s, int frame,
                      int cx, int cy, float scale)
{
    if (!s || fb == NULL) {
        return;
    }
    if (scale <= 0.02f) {
        return;
    }
    if (scale > 0.98f) {
        aqua_blit(fb, fbw, fbh, s, frame, cx, cy);
        return;
    }
    const int total = s->hdr->total;
    if (frame < 0 || frame >= total) {
        frame %= total;
        if (frame < 0) frame += total;
    }
    const int sw = s->hdr->w;
    const int sh = s->hdr->h;
    const uint16_t *src = s->frames + (size_t)frame * sw * sh;

    int dw = (int)((float)sw * scale + 0.5f);
    int dh = (int)((float)sh * scale + 0.5f);
    if (dw < 2) dw = 2;
    if (dh < 2) dh = 2;

    int x0 = cx - (dw >> 1);
    int y0 = cy - (dh >> 1);
    for (int dy = 0; dy < dh; dy++) {
        int py = y0 + dy;
        if (py < 0 || py >= fbh) {
            continue;
        }
        int sy = dy * sh / dh;
        const uint16_t *sr = src + (size_t)sy * sw;
        for (int dx = 0; dx < dw; dx++) {
            int px = x0 + dx;
            if (px < 0 || px >= fbw) {
                continue;
            }
            uint16_t v = sr[dx * sw / dw];
            if (v) {
                fb[(size_t)py * fbw + px] = v;
            }
        }
    }
}
