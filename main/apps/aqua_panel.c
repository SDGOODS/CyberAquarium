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
 * aqua_panel.c —— 选鱼面板
 *
 * 圆屏安全区 x,y ∈ [60,300]，所有控件都排在这个 240×240 的方框里。
 * 不重建 LVGL 对象树（切画风时只换图），避免每次开面板都抖一下。
 */

#include "aqua_panel.h"
#include "aqua_assets.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"

LV_FONT_DECLARE(si_yuan_black_icon_16);

static const char *TAG = "aqua_panel";

#define GRID_COLS   5
#define GRID_ROWS   3
#define TILE        52
#define TILE_GAP    4
#define GRID_X      ((360 - (GRID_COLS * TILE + (GRID_COLS - 1) * TILE_GAP)) / 2)
/* 网格活动区：上沿 92，下沿留给底部按钮条（BAR_Y）。三行时占满，两行时垂直居中。 */
#define GRID_TOP    92
#define GRID_BOTTOM 256
#define GRID_Y      GRID_TOP
#define STEP_BTN    40
#define STEP_PITCH  46      /* 4 行：76 / 122 / 168 / 214，末行下沿 254 */

/* 底部按钮条：切页 / 关闭都放在拇指最容易够到的下沿。
 * 两个 96×46 的方块对称排在圆心两侧，最外下角 (78,312)/(282,312) 距圆心 167px，
 * 在 176px 可视圆内。 */
#define BAR_W       96
#define BAR_H       46
#define BAR_GAP     12
#define BAR_Y       266
#define BAR_X0      (180 - BAR_GAP / 2 - BAR_W)

/* ---- 触摸热区 ------------------------------------------------------------
 * 圆屏下沿/边角的触摸有非线性偏差（同一块玻璃，贴边处报点上飘十几像素），
 * 所以每个可点控件都拆成两层：
 *   视觉层（圆角、描边）+ 透明热区（比视觉大一圈，只有它接事件）。
 * 热区尺寸按「相邻热区正好相接、不重叠」定，既吃掉视觉之间的缝隙，
 * 又不会让点 A 触发 B。
 *   - 步进键 44 → 热区 54（行距也是 54，上下正好相接）
 *   - 鱼种格网格用一个整体热区，按最近格心取整（缝隙 4px 也被吃掉，
 *     网格外扩 8px 也算最近的格子，边缘那几格不用点准圆心）
 *   - 底栏按钮 96×46 → 热区 104×56
 */
#define STEP_HIT    STEP_PITCH   /* 热区 = 行距 ⇒ 上下相邻正好相接、不重叠 */
#define GRID_HIT_PAD 6
#define BAR_HIT_W   (BAR_W + BAR_GAP)   /* 相邻两键的热区正好相接，中间不留死缝 */
#define BAR_HIT_H   (BAR_H + 10)

#define C_BG        0x0B1119
#define C_TILE      0x16202C
#define C_TILE_ON   0x1B3A38
#define C_EDGE      0x39454F
#define C_EDGE_ON   0x6FE3C4
#define C_TEXT      0xE8EEF2
#define C_DIM       0x8A98A4

static lv_obj_t  *s_root;
static lv_obj_t  *s_page_fish;
static lv_obj_t  *s_page_setup;
static lv_obj_t  *s_tiles[GRID_COLS * GRID_ROWS];
static lv_img_dsc_t s_tile_dsc[GRID_COLS * GRID_ROWS];
static lv_obj_t  *s_title;
static lv_obj_t  *s_btn_page;
static lv_obj_t  *s_grid_hit;
static lv_obj_t  *s_val[4];
static lv_obj_t  *s_btn_apply;
static aqua_scene_t *s_scene;
static void     (*s_on_change)(void);
static bool       s_open;
static bool       s_on_setup;

static void refresh_values(void);

static lv_color_t col(uint32_t hex)
{
    return lv_color_hex(hex);
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text, uint32_t color, int x, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &si_yuan_black_icon_16, 0);
    lv_obj_set_style_text_color(l, col(color), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

/* ---------------------------------------------------------------- 应用参数 */

static void apply_change(void)
{
    aqua_params_save(s_scene->style, &s_scene->params);
    if (s_on_change) {
        s_on_change();
    }
}

/* 当前画风里被选中的种类数（全关时缸里保底 1 种，和 aqua_scene 的池子规则一致） */
static int kind_on_count(void)
{
    const int n = aqua_style_kind_count(s_scene->style);
    int on = 0;
    for (int i = 0; i < n; i++) {
        on += s_scene->params.on[i] ? 1 : 0;
    }
    return on > 0 ? on : 1;
}

/* ---------------------------------------------------------------- 鱼种格 */

static void refresh_tiles(void)
{
    const int n = aqua_style_kind_count(s_scene->style);
    /* 网格按实际行数在 [GRID_TOP, GRID_BOTTOM] 里垂直居中：
     * 9 种鱼只占两行，从固定的 y=92 排会吊在半空；13 种（写实缸）占三行，正好顶到上沿。 */
    const int rows = (n + GRID_COLS - 1) / GRID_COLS;
    const int gh = rows * TILE + (rows - 1) * TILE_GAP;
    int y0 = GRID_TOP + (GRID_BOTTOM - GRID_TOP - gh) / 2;
    if (y0 < GRID_TOP) {
        y0 = GRID_TOP;
    }

    for (int i = 0; i < GRID_COLS * GRID_ROWS; i++) {
        lv_obj_t *tile = s_tiles[i];
        if (i >= n) {
            lv_obj_add_flag(tile, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(tile, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(tile,
                       GRID_X + (i % GRID_COLS) * (TILE + TILE_GAP),
                       y0 + (i / GRID_COLS) * (TILE + TILE_GAP));

        const bool on = s_scene->params.on[i] != 0;
        lv_obj_set_style_bg_color(tile, col(on ? C_TILE_ON : C_TILE), 0);
        lv_obj_set_style_border_color(tile, col(on ? C_EDGE_ON : C_EDGE), 0);

        const char *spr_name = aqua_style_kind_sprite(s_scene->style, i);
        char buf[48];
        snprintf(buf, sizeof(buf), "thumb_%s", spr_name ? spr_name : "");
        const aqua_spr_t *sp = aqua_spr(buf);
        if (sp && aqua_spr_dsc(sp, 0, &s_tile_dsc[i])) {
            lv_obj_t *img = lv_obj_get_child(tile, 0);
            if (img) {
                lv_img_set_src(img, &s_tile_dsc[i]);
            }
        }
    }
    /* 热区跟着网格走（行数不同时 y0 会变） */
    if (s_grid_hit) {
        lv_obj_set_pos(s_grid_hit, GRID_X - GRID_HIT_PAD, y0 - GRID_HIT_PAD);
        lv_obj_set_size(s_grid_hit,
                        GRID_COLS * TILE + (GRID_COLS - 1) * TILE_GAP + 2 * GRID_HIT_PAD,
                        gh + 2 * GRID_HIT_PAD);
    }

    if (s_title && !s_on_setup) {
        int on = 0;
        for (int i = 0; i < n; i++) {
            on += s_scene->params.on[i] ? 1 : 0;
        }
        char t[32];
        snprintf(t, sizeof(t), "FISH  %d/%d", on, n);
        lv_label_set_text(s_title, t);
    }
}

static void toggle_kind(int idx)
{
    if (idx < 0 || idx >= AQUA_MAX_KINDS) {
        return;
    }
    s_scene->params.on[idx] = s_scene->params.on[idx] ? 0 : 1;
    /* 新选中一种鱼就把条数顶上去，保证"打个勾缸里就多一条" */
    if (s_scene->params.on[idx] && s_scene->params.count < kind_on_count()) {
        s_scene->params.count = (uint8_t)kind_on_count();
    }
    refresh_tiles();
    refresh_values();
    apply_change();
    ESP_LOGI(TAG, "kind %d -> %d", idx, s_scene->params.on[idx]);
}

/* 网格命中换算（纯函数，串口 h 用固定样本自证）。
 * rx/ry 是相对热区左上角的坐标；返回 -1 = 落空。
 * 规则：取「最近的格心」。这样 4px 的格间缝隙、以及网格外扩的 GRID_HIT_PAD
 * 都归给最近的格子 —— 圆屏边缘那几格不用点准圆心。 */
static int grid_hit_index(int rx, int ry, int n, int rows)
{
    const int step = TILE + TILE_GAP;
    const int x = rx - GRID_HIT_PAD - TILE / 2;   /* 相对第 0 列格心 */
    const int y = ry - GRID_HIT_PAD - TILE / 2;
    int col = x < 0 ? 0 : (x + step / 2) / step;
    int row = y < 0 ? 0 : (y + step / 2) / step;
    if (col > GRID_COLS - 1) {
        col = GRID_COLS - 1;
    }
    if (row > rows - 1) {
        row = rows - 1;
    }
    const int idx = row * GRID_COLS + col;
    return idx < n ? idx : -1;      /* 最后一行右侧的空位 */
}

/* 网格整体热区：一个对象收全部点击，再换算到格子 */
static void on_grid_hit(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) {
        return;
    }
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);

    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);

    const int n = aqua_style_kind_count(s_scene->style);
    const int rows = (n + GRID_COLS - 1) / GRID_COLS;
    const int idx = grid_hit_index((int)pt.x - a.x1, (int)pt.y - a.y1, n, rows);
    ESP_LOGI(TAG, "grid (%d,%d) -> %d", (int)pt.x, (int)pt.y, idx);
    if (idx >= 0) {
        toggle_kind(idx);
    }
}

/* 自证：样本坐标按几何手算（n=9 → 2 行 5 列，热区外扩 6px、步距 56、
 * 格子视觉 52），期望值不从 grid_hit_index 反推。串口 h 触发。 */
void aqua_panel_hit_selftest(void)
{
    static const struct { int rx, ry, want; const char *what; } cs[] = {
        {  32,  32, 0, "tile0 center" },
        { 256,  32, 4, "tile4 center" },
        {  32,  88, 5, "tile5 center (row1 col0)" },
        {   0,  32, 0, "6px left of tile0 -> still 0" },
        { 260,  32, 4, "4px right of tile4 -> still 4" },
        {  32,   0, 0, "6px above row0 -> still 0" },
        {  32, 120, 5, "6px below last row -> still row1" },
        {  90,  32, 1, "2px right of tile1 center" },
        { 118,  32, 2, "26px left of tile2 center" },
        {  60,  32, 1, "mid of 4px gap, nearer tile1" },
        {  59,  32, 0, "mid of 4px gap, nearer tile0" },
        { 256,  88,-1, "empty slot (10th) must be dead" },
    };
    int pass = 0;
    const int total = (int)(sizeof(cs) / sizeof(cs[0]));
    for (int i = 0; i < total; i++) {
        const int got = grid_hit_index(cs[i].rx, cs[i].ry, 9, 2);
        if (got == cs[i].want) {
            pass++;
        } else {
            ESP_LOGW(TAG, "hit case %d FAIL (%s): got %d want %d", i, cs[i].what,
                     got, cs[i].want);
        }
    }
    /* 顺带把三块热区的实际边界打出来，证明它们互不重叠：
     * 步进键 54 / 行距 54 → 相接；网格下沿 = 92+164+6 = 262 < 底栏上沿 263 */
    ESP_LOGI(TAG, "hit zones: grid rows3 bottom=%d, bar y=[%d..%d], step=%d pitch=54",
             GRID_TOP + 3 * TILE + 2 * TILE_GAP + GRID_HIT_PAD,
             BAR_Y - (BAR_HIT_H - BAR_H) / 2 + 2,
             BAR_Y - (BAR_HIT_H - BAR_H) / 2 + 2 + BAR_HIT_H, STEP_HIT);
    ESP_LOGI(TAG, "hit selftest %d/%d", pass, total);
}

/* ---------------------------------------------------------------- 参数行 */

static void refresh_values(void)
{
    static const char *const feed_name[] = { "OFF", "30s", "90s", "5m" };
    static const char *const fish_name[] = { "OFF", "1", "2", "3" };
    char b[16];
    /* 老 NVS 里可能存着 count < 种类数：纠正后写回，别让界面和缸里两套数。
     * 缸那边 count_for_pool() 也用同一个下限，所以这里不必再回调重排。 */
    const int floor = kind_on_count();
    if (s_scene->params.count < floor) {
        s_scene->params.count = (uint8_t)floor;
        aqua_params_save(s_scene->style, &s_scene->params);
    }
    snprintf(b, sizeof(b), "%d", s_scene->params.count);
    lv_label_set_text(s_val[0], b);
    snprintf(b, sizeof(b), "%d", s_scene->params.plants);
    lv_label_set_text(s_val[1], b);
    lv_label_set_text(s_val[2], feed_name[s_scene->params.feed > 3 ? 3 : s_scene->params.feed]);
    lv_label_set_text(s_val[3], fish_name[s_scene->params.fishing > 3 ? 3 : s_scene->params.fishing]);
}

static void step_apply(int row, int dir)
{
    aqua_params_t *p = &s_scene->params;

    switch (row) {
    case 0: {
        /* 下限是"选中的种类数"：条数少于种类数就一定会有选中的鱼进不了缸 */
        const int floor = kind_on_count();
        if (dir > 0 && p->count < AQUA_MAX_FISH) p->count++;
        else if (dir < 0 && p->count > floor) p->count--;
        break;
    }
    case 1:
        if (dir > 0 && p->plants < 6) p->plants++;
        else if (dir < 0 && p->plants > 0) p->plants--;
        break;
    case 2:
        if (dir > 0 && p->feed < 3) p->feed++;
        else if (dir < 0 && p->feed > 0) p->feed--;
        break;
    case 3:
        /* 0=关，1/2/3 = 难度档（3 最友好：窗口 1.5s、鱼来得最快） */
        if (dir > 0 && p->fishing < 3) p->fishing++;
        else if (dir < 0 && p->fishing > 0) p->fishing--;
        break;
    default:
        break;
    }
    refresh_values();
    apply_change();
}

/* 热区回调：user_data = row * 2 + (dir > 0 ? 1 : 0)，一个整数搞定两个参数 */
static void on_step_hit(lv_event_t *e)
{
    const int v = (int)(intptr_t)lv_event_get_user_data(e);
    step_apply(v >> 1, (v & 1) ? +1 : -1);
}

/* 视觉层：纯装饰，命中交给热区（CLICKABLE 关掉，避免两个对象都绑回调） */
static lv_obj_t *make_step_btn(lv_obj_t *parent, int x, int y, const char *glyph)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, STEP_BTN, STEP_BTN);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, STEP_BTN / 2, 0);
    lv_obj_set_style_bg_color(b, col(0x24323F), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, col(0x5E7080), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, glyph);
    lv_obj_set_style_text_font(l, &si_yuan_black_icon_16, 0);
    lv_obj_set_style_text_color(l, col(C_TEXT), 0);
    lv_obj_center(l);
    return b;
}

/* 透明热区：居中盖在视觉键上，比它大一圈 */
static void make_step_hit(lv_obj_t *parent, int row, int dir, int btn_x, int btn_y)
{
    lv_obj_t *h = lv_obj_create(parent);
    lv_obj_set_size(h, STEP_HIT, STEP_HIT);
    lv_obj_set_pos(h, btn_x + STEP_BTN / 2 - STEP_HIT / 2,
                      btn_y + STEP_BTN / 2 - STEP_HIT / 2);
    lv_obj_set_style_bg_opa(h, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(h, 0, 0);
    lv_obj_set_style_radius(h, STEP_HIT / 2, 0);
    lv_obj_set_style_pad_all(h, 0, 0);
    lv_obj_clear_flag(h, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(h, on_step_hit, LV_EVENT_CLICKED,
                        (void *)(intptr_t)(row * 2 + (dir > 0 ? 1 : 0)));
}

/* ---------------------------------------------------------------- 页面切换 */

static void show_page(bool setup)
{
    s_on_setup = setup;
    if (setup) {
        lv_obj_add_flag(s_page_fish, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_page_setup, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_title, "SETUP");
        lv_label_set_text(lv_obj_get_child(s_btn_page, 0), "FISH");
    } else {
        lv_obj_add_flag(s_page_setup, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_page_fish, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(lv_obj_get_child(s_btn_page, 0), "SETUP");
        refresh_tiles();
    }
}

static void on_page_clicked(lv_event_t *e)
{
    (void)e;
    show_page(!s_on_setup);
}

static void on_close_clicked(lv_event_t *e)
{
    (void)e;
    aqua_panel_close();
}

/* 底栏按钮热区：比视觉大一圈，向下多给一点（圆屏最下沿最容易点偏） */
static void make_bar_hit(lv_obj_t *parent, int x, int y, lv_event_cb_t cb)
{
    lv_obj_t *h = lv_obj_create(parent);
    lv_obj_set_size(h, BAR_HIT_W, BAR_HIT_H);
    lv_obj_set_pos(h, x - (BAR_HIT_W - BAR_W) / 2, y - (BAR_HIT_H - BAR_H) / 2 + 2);
    lv_obj_set_style_bg_opa(h, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(h, 0, 0);
    lv_obj_set_style_radius(h, BAR_HIT_H / 2, 0);
    lv_obj_set_style_pad_all(h, 0, 0);
    lv_obj_clear_flag(h, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(h, cb, LV_EVENT_CLICKED, NULL);
}

/* ---------------------------------------------------------------- 公共接口 */

void aqua_panel_init(lv_obj_t *parent, aqua_scene_t *scene, void (*on_change)(void))
{
    if (s_root) {
        return;
    }
    s_scene = scene;
    s_on_change = on_change;

    s_root = lv_obj_create(parent);
    lv_obj_set_size(s_root, 360, 360);
    lv_obj_set_pos(s_root, 0, 0);
    lv_obj_set_style_radius(s_root, 0, 0);
    lv_obj_set_style_bg_color(s_root, col(C_BG), 0);
    lv_obj_set_style_bg_opa(s_root, 238, 0);   /* 留一点透明：调参时能看见缸里的变化 */
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    /* 标题在顶部；切页 / 关闭在底部条（拇指最近处） */
    s_title = make_label(s_root, "FISH", C_TEXT, 0, 56);
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 56);

    s_btn_page = lv_btn_create(s_root);
    lv_obj_set_size(s_btn_page, BAR_W, BAR_H);
    lv_obj_set_pos(s_btn_page, BAR_X0, BAR_Y);
    lv_obj_set_style_radius(s_btn_page, BAR_H / 2, 0);
    lv_obj_set_style_bg_color(s_btn_page, col(C_TILE), 0);
    lv_obj_set_style_border_width(s_btn_page, 1, 0);
    lv_obj_set_style_border_color(s_btn_page, col(C_EDGE), 0);
    lv_obj_set_style_shadow_width(s_btn_page, 0, 0);
    lv_obj_clear_flag(s_btn_page, LV_OBJ_FLAG_CLICKABLE);   /* 命中交给下面的热区 */
    make_bar_hit(s_root, BAR_X0, BAR_Y, on_page_clicked);
    {
        lv_obj_t *l = lv_label_create(s_btn_page);
        lv_label_set_text(l, "SETUP");
        lv_obj_set_style_text_font(l, &si_yuan_black_icon_16, 0);
        lv_obj_set_style_text_color(l, col(C_TEXT), 0);
        lv_obj_center(l);
    }

    lv_obj_t *btn_close = lv_btn_create(s_root);
    lv_obj_set_size(btn_close, BAR_W, BAR_H);
    lv_obj_set_pos(btn_close, BAR_X0 + BAR_W + BAR_GAP, BAR_Y);
    lv_obj_set_style_radius(btn_close, BAR_H / 2, 0);
    lv_obj_set_style_bg_color(btn_close, col(C_TILE), 0);
    lv_obj_set_style_border_width(btn_close, 1, 0);
    lv_obj_set_style_border_color(btn_close, col(C_EDGE), 0);
    lv_obj_set_style_shadow_width(btn_close, 0, 0);
    lv_obj_clear_flag(btn_close, LV_OBJ_FLAG_CLICKABLE);
    make_bar_hit(s_root, BAR_X0 + BAR_W + BAR_GAP, BAR_Y, on_close_clicked);
    {
        lv_obj_t *l = lv_label_create(btn_close);
        lv_label_set_text(l, "CLOSE");     /* 96px 宽的按钮里放单个 X 太像装饰，写成字 */
        lv_obj_set_style_text_font(l, &si_yuan_black_icon_16, 0);
        lv_obj_set_style_text_color(l, col(C_TEXT), 0);
        lv_obj_center(l);
    }

    /* ---- FISH 页：5x3 网格 ---- */
    s_page_fish = lv_obj_create(s_root);
    lv_obj_set_size(s_page_fish, 360, 360);
    lv_obj_set_pos(s_page_fish, 0, 0);
    lv_obj_set_style_bg_opa(s_page_fish, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_page_fish, 0, 0);
    lv_obj_set_style_pad_all(s_page_fish, 0, 0);
    lv_obj_clear_flag(s_page_fish, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_page_fish, LV_OBJ_FLAG_CLICKABLE);   /* 空白处点按穿透到根 */

    for (int i = 0; i < GRID_COLS * GRID_ROWS; i++) {
        const int cx = GRID_X + (i % GRID_COLS) * (TILE + TILE_GAP);
        const int cy = GRID_Y + (i / GRID_COLS) * (TILE + TILE_GAP);
        lv_obj_t *t = lv_obj_create(s_page_fish);
        lv_obj_set_size(t, TILE, TILE);
        lv_obj_set_pos(t, cx, cy);
        lv_obj_set_style_radius(t, TILE / 2, 0);
        lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(t, 2, 0);
        lv_obj_set_style_pad_all(t, 1, 0);
        lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(t, LV_OBJ_FLAG_CLICKABLE);   /* 命中由网格热区换算 */

        lv_obj_t *img = lv_img_create(t);
        lv_obj_center(img);

        s_tiles[i] = t;
    }

    /* 网格热区放在所有格子之后：z 序在上，才收得到点击 */
    s_grid_hit = lv_obj_create(s_page_fish);
    lv_obj_set_style_bg_opa(s_grid_hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_grid_hit, 0, 0);
    lv_obj_set_style_radius(s_grid_hit, 0, 0);
    lv_obj_set_style_pad_all(s_grid_hit, 0, 0);
    lv_obj_clear_flag(s_grid_hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_grid_hit, on_grid_hit, LV_EVENT_CLICKED, NULL);

    /* ---- SETUP 页：三行步进器 ---- */
    s_page_setup = lv_obj_create(s_root);
    lv_obj_set_size(s_page_setup, 360, 360);
    lv_obj_set_pos(s_page_setup, 0, 0);
    lv_obj_set_style_bg_opa(s_page_setup, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_page_setup, 0, 0);
    lv_obj_set_style_pad_all(s_page_setup, 0, 0);
    lv_obj_clear_flag(s_page_setup, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_page_setup, LV_OBJ_FLAG_CLICKABLE);

    static const char *const names[4] = { "COUNT", "PLANTS", "FEED", "FISHING" };
    for (int r = 0; r < 4; r++) {
        const int y = 76 + r * STEP_PITCH;
        /* 标签从 x=56 起排：'PLANTS'/'FISHING' 七个字母在 16px 字体下约 66px 宽，
         * 从 x=80 起会顶到减号键（x=138）上 */
        make_label(s_page_setup, names[r], C_DIM, 52, y + 12);
        make_step_btn(s_page_setup, 138, y, "-");
        make_step_hit(s_page_setup, r, -1, 138, y);
        s_val[r] = make_label(s_page_setup, "0", C_TEXT, 193, y + 12);
        lv_obj_set_width(s_val[r], 40);
        lv_obj_set_style_text_align(s_val[r], LV_TEXT_ALIGN_CENTER, 0);
        make_step_btn(s_page_setup, 234, y, "+");
        make_step_hit(s_page_setup, r, +1, 234, y);
    }

    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    s_open = false;
}

void aqua_panel_open(void)
{
    if (!s_root || s_open) {
        return;
    }
    s_open = true;
    show_page(false);
    refresh_values();
    refresh_tiles();
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_root);
    ESP_LOGI(TAG, "open");
}

void aqua_panel_close(void)
{
    if (!s_root || !s_open) {
        return;
    }
    s_open = false;
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    ESP_LOGI(TAG, "close");
}

bool aqua_panel_is_open(void)
{
    return s_open;
}

void aqua_panel_rebuild(void)
{
    if (!s_root) {
        return;
    }
    show_page(false);
    refresh_values();
    refresh_tiles();
}

void aqua_panel_show_setup(bool on)
{
    if (!s_root) {
        return;
    }
    show_page(on);
    refresh_values();
    refresh_tiles();
}
