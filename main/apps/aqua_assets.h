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
 * aqua_assets.h —— 赛博鱼缸资源包解析
 *
 * 素材由 tools/convert_assets.py 从 CyberAquarium（GPL-3.0）烘焙：
 *   320x240 原图 → 1.5x → 360x360 圆屏
 *
 * 两种包：
 *   SAPK  精灵包（带透明键 0）
 *   SBGP  背景包（不透明）
 * 数据都以 EMBED_FILES 嵌在固件 rodata 里，直接零拷贝访问。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "lvgl.h"

typedef struct __attribute__((packed)) {
    char     name[20];
    uint16_t w;
    uint16_t h;
    uint8_t  nframes;   /* 右向帧数（其余为左向镜像） */
    uint8_t  total;     /* 总帧数 */
    uint16_t pad;
    uint32_t offset;    /* 相对数据区 */
} aqua_spr_hdr_t;

typedef struct {
    const aqua_spr_hdr_t *hdr;
    const uint16_t       *frames;   /* RGB565，已按 LV_COLOR_16_SWAP 交换 */
} aqua_spr_t;

/* 背景包条目 */
typedef struct __attribute__((packed)) {
    char     name[20];
    uint16_t w;
    uint16_t h;
    uint32_t offset;
} aqua_bg_hdr_t;

/* 初始化：校验魔数，建立精灵索引表。失败返回 false（屏上显示错误而不是静默黑屏）。 */
bool aqua_assets_init(void);

/* 按名字取精灵；找不到返回 NULL。 */
const aqua_spr_t *aqua_spr(const char *name);

/* 按名字取背景像素（RGB565，top-down）；找不到返回 NULL。 */
const uint16_t *aqua_bg(const char *name, uint16_t *w, uint16_t *h);

/* 以 (cx,cy) 为中心把一帧合成到 fb（透明键 0 跳过），自动裁剪到画布内。 */
void aqua_blit(uint16_t *fb, int fbw, int fbh, const aqua_spr_t *s, int frame, int cx, int cy);

/* 缩放 blit（最近邻），(cx,cy) 为中心。钓鱼时鱼飞向计数板会缩小。 */
void aqua_blit_scaled(uint16_t *fb, int fbw, int fbh, const aqua_spr_t *s, int frame,
                      int cx, int cy, float scale);

/* 把一帧画到 fb 的左上角 (x,y)（锚点左上），用于铺底。 */
void aqua_blit_at(uint16_t *fb, int fbw, int fbh, const aqua_spr_t *s, int frame, int x, int y);

/* 把某帧包装成 lv_img_dsc_t（零拷贝指向 flash），给 LVGL 控件直接用。 */
bool aqua_spr_dsc(const aqua_spr_t *s, int frame, lv_img_dsc_t *dsc);
