#include "ui_view_player.h"

#include "ui_manager.h"
#include "ui_theme.h"
#include "ui_fonts.h"
#include "ui_icons.h"

#include "player_service.h"

#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------
 * 页面内对象
 * --------------------------------------------------------------- */
static lv_obj_t *s_screen       = NULL;
static lv_obj_t *s_page         = NULL;

static lv_obj_t *s_lbl_badge    = NULL;  /* 顶部格式徽标文案 */
static lv_obj_t *s_lbl_title    = NULL;  /* 曲名 */
static lv_obj_t *s_lbl_artist   = NULL;  /* 副行：艺术家 */
static lv_obj_t *s_lbl_rate     = NULL;  /* 副行：采样率/位深 */

static lv_obj_t *s_prog_fill    = NULL;  /* 进度条填充 */
static lv_obj_t *s_prog_knob    = NULL;  /* 进度条滑块 */
static lv_obj_t *s_lbl_time_cur = NULL;
static lv_obj_t *s_lbl_time_tot = NULL;

static lv_obj_t *s_btn_play     = NULL;
static lv_obj_t *s_play_icon    = NULL;  /* 主键内的 play/pause 图标 */

/* 5 键控制栏新增：随机与循环模式按钮 */
static lv_obj_t *s_btn_shuffle  = NULL;
static lv_obj_t *s_img_shuffle  = NULL;
static lv_obj_t *s_btn_repeat   = NULL;
static lv_obj_t *s_img_repeat   = NULL;

/* 模式状态 */
static bool s_shuffle_on = false;
static int  s_repeat_mode = 0;  /* 0: 列表循环 (All), 1: 单曲循环 (1), 2: 顺序播放 (Off) */

static char s_cover_path[PLAYER_PATH_SIZE] = {0};

/* 居中弹出式 HUD 胶囊（用于手势音量调节与播放模式切换提示） */
static lv_obj_t *s_hud          = NULL;
static lv_obj_t *s_hud_icon     = NULL;
static lv_obj_t *s_lbl_hud      = NULL;
static lv_timer_t *s_hud_timer  = NULL;

/* 进度防抖缓存 */
static int s_last_pct = -1;
static int s_last_state = -1;

/* ---------------------------------------------------------------
 * 小工具
 * --------------------------------------------------------------- */
static lv_obj_t* make_transparent(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(o, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    return o;
}

static void label_ellipsis(lv_obj_t *lbl, int w)
{
    if (!lbl) return;
    lv_obj_set_width(lbl, w);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
}

static void fmt_khz(char *out, size_t out_len, uint32_t sr)
{
    if (sr % 1000u == 0u) {
        snprintf(out, out_len, "%lukHz", (unsigned long)(sr / 1000u));
    } else {
        snprintf(out, out_len, "%.1fkHz", (double)sr / 1000.0);
    }
}

static const char* decoder_type_name(const audio_track_info_t &track)
{
    switch (track.type) {
        case DECODER_TYPE_FLAC:    return "FLAC";
        case DECODER_TYPE_WAV:     return "WAV";
        case DECODER_TYPE_MP3:     return "MP3";
        case DECODER_TYPE_AAC_M4A: return "AAC";
        case DECODER_TYPE_DSD_DSF: return track.fmt.sample_rate == 352800 ? "DSD128" : "DSD64";
        default:                   return "PCM";
    }
}

/* ---------------------------------------------------------------
 * 统一 HUD 弹出管理
 * --------------------------------------------------------------- */
static void hud_timeout_cb(lv_timer_t *t)
{
    if (s_hud) lv_obj_add_flag(s_hud, LV_OBJ_FLAG_HIDDEN);
    lv_timer_pause(t);
}

static void hud_show(const lv_img_dsc_t *icon, const char *text, lv_color_t icon_col)
{
    if (!s_hud) return;
    if (s_hud_icon && icon) {
        lv_img_set_src(s_hud_icon, icon);
        lv_obj_set_style_img_recolor(s_hud_icon, icon_col, 0);
        lv_obj_set_style_img_recolor_opa(s_hud_icon, LV_OPA_COVER, 0);
    }
    if (s_lbl_hud && text) {
        lv_label_set_text(s_lbl_hud, text);
    }
    lv_obj_clear_flag(s_hud, LV_OBJ_FLAG_HIDDEN);
    if (!s_hud_timer) {
        s_hud_timer = lv_timer_create(hud_timeout_cb, 1200, NULL);
    } else {
        lv_timer_reset(s_hud_timer);
        lv_timer_resume(s_hud_timer);
    }
}

/* ---------------------------------------------------------------
 * 播放模式按钮刷新
 * --------------------------------------------------------------- */
static void update_mode_buttons(void)
{
    if (s_img_shuffle) {
        lv_obj_set_style_img_recolor(s_img_shuffle,
            s_shuffle_on ? UI_COL_ACCENT : UI_COL_TEXT3, 0);
    }
    if (s_btn_shuffle) {
        lv_obj_set_style_bg_opa(s_btn_shuffle, s_shuffle_on ? LV_OPA_40 : LV_OPA_TRANSP, 0);
    }

    if (s_img_repeat) {
        bool active = (s_repeat_mode < 2);
        lv_img_set_src(s_img_repeat,
            (s_repeat_mode == 1) ? &ui_icon_repeat_one : &ui_icon_repeat);
        lv_obj_set_style_img_recolor(s_img_repeat,
            active ? UI_COL_ACCENT : UI_COL_TEXT3, 0);
    }
    if (s_btn_repeat) {
        bool active = (s_repeat_mode < 2);
        lv_obj_set_style_bg_opa(s_btn_repeat, active ? LV_OPA_40 : LV_OPA_TRANSP, 0);
    }
}

/* ---------------------------------------------------------------
 * 按键 / 手势回调
 * --------------------------------------------------------------- */
static void btn_play_click_cb(lv_event_t *e)
{
    (void)e;
    player_status_t st;
    player_get_status(&st);
    if (st.state == PLAYER_STATE_PLAYING) {
        player_pause();
    } else if (st.state == PLAYER_STATE_PAUSED) {
        player_resume();
    } else if (st.state == PLAYER_STATE_COMPLETED && st.current_path[0]) {
        player_play(st.current_path);
    } else if (st.state == PLAYER_STATE_STOPPED && !st.current_path[0]) {
        player_play(PLAYER_DEMO_PATH);
    }
}

static void btn_home_click_cb(lv_event_t *e)
{
    (void)e;
    ui_switch_view(UI_VIEW_HOME);
}

static void prev_cb(lv_event_t *e) { (void)e; player_prev(); }
static void next_cb(lv_event_t *e) { (void)e; player_next(); }

static void shuffle_click_cb(lv_event_t *e)
{
    (void)e;
    s_shuffle_on = !s_shuffle_on;
    if (s_shuffle_on) {
        player_set_play_mode(PLAY_MODE_SHUFFLE);
        hud_show(&ui_icon_shuffle, "随机播放: 开", UI_COL_ACCENT);
    } else {
        player_set_play_mode((s_repeat_mode == 1) ? PLAY_MODE_REPEAT_ONE : PLAY_MODE_REPEAT_ALL);
        hud_show(&ui_icon_shuffle, "随机播放: 关", UI_COL_TEXT2);
    }
    update_mode_buttons();
}

static void repeat_click_cb(lv_event_t *e)
{
    (void)e;
    s_repeat_mode = (s_repeat_mode + 1) % 3;
    if (s_repeat_mode == 0) {
        if (!s_shuffle_on) player_set_play_mode(PLAY_MODE_REPEAT_ALL);
        hud_show(&ui_icon_repeat, "列表循环", UI_COL_ACCENT);
    } else if (s_repeat_mode == 1) {
        if (!s_shuffle_on) player_set_play_mode(PLAY_MODE_REPEAT_ONE);
        hud_show(&ui_icon_repeat_one, "单曲循环", UI_COL_ACCENT);
    } else {
        hud_show(&ui_icon_repeat, "顺序播放", UI_COL_TEXT2);
    }
    update_mode_buttons();
}

void ui_player_volume_step(int delta)
{
    player_status_t st;
    player_get_status(&st);
    int v = (int)st.volume + delta;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    if (player_set_volume((uint8_t)v) != ESP_OK) return;
    if (ui_get_current_view() != UI_VIEW_PLAYER) return;

    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", v);
    hud_show(&ui_icon_volume, buf, UI_COL_ACCENT);
}

/* 手势只由封面所在的透明触控区接收。按下后即锁定目标，越界就取消，
 * 松手才执行，避免跨过进度条或按钮时既切歌又点击。 */
static void player_swipe_cb(lv_event_t *e)
{
    static lv_point_t start;
    static uint32_t started;
    static bool active;
    const lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED) return;
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    if (code == LV_EVENT_PRESSED) {
        start = p;
        started = lv_tick_get();
        active = true;
        return;
    }
    if (!active) return;
    lv_area_t bounds;
    lv_obj_get_coords(lv_event_get_current_target(e), &bounds);
    if (p.x < bounds.x1 || p.x > bounds.x2 || p.y < bounds.y1 || p.y > bounds.y2 ||
        lv_tick_elaps(started) > 900) active = false;
    if (!active || code != LV_EVENT_RELEASED) return;
    active = false;
    int dx = p.x - start.x, dy = p.y - start.y;
    int ax = LV_ABS(dx), ay = LV_ABS(dy);
    if (ay >= 46 && ay * 2 >= ax * 3) ui_player_volume_step(dy < 0 ? +5 : -5);
    else if (ax >= 54 && ax * 2 >= ay * 3) {
        if (dx < 0) player_next();
        else player_prev();
    }
}

/* 按钮只接受轻点。进度条允许水平拖动，纵向偏移过大时取消定位。 */
static void guard_drag_cb(lv_event_t *e)
{
    static lv_point_t start;
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) start = p;
    else if (LV_ABS(p.y - start.y) > 14 ||
             (!lv_event_get_user_data(e) && LV_ABS(p.x - start.x) > 14)) {
        lv_indev_wait_release(indev);
    }
}

static void guard_control(lv_obj_t *obj, bool seek = false)
{
    lv_obj_add_flag(obj, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(obj, guard_drag_cb, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(obj, guard_drag_cb, LV_EVENT_PRESSING, seek ? obj : nullptr);
}

static void progress_tap_cb(lv_event_t *e)
{
    lv_obj_t *bg = lv_event_get_current_target(e);
    lv_indev_t *indev = lv_indev_get_act();
    if (!bg || !indev) return;

    lv_point_t p;
    lv_indev_get_point(indev, &p);
    lv_area_t c;
    lv_obj_get_coords(bg, &c);
    int w = lv_area_get_width(&c);
    if (w <= 0) return;

    player_status_t st;
    player_get_status(&st);
    if (!st.total_time_sec || w < 2) return;
    int offset = p.x - c.x1;
    if (offset < 0) offset = 0;
    if (offset >= w) offset = w - 1;
    player_seek((uint32_t)((uint64_t)st.total_time_sec * offset / (w - 1)));
}

/* ---------------------------------------------------------------
 * 创建播放页
 * --------------------------------------------------------------- */
lv_obj_t* ui_view_player_create(void)
{
    s_last_pct = -1;
    s_last_state = -1;
    s_cover_path[0] = 0;
    s_screen = ui_screen_create();
    s_page   = ui_page_create(s_screen);   /* 内边距 18/14，内容宽 424 */

    /* ===== 1. 顶部 header：高 28，两端留白对齐 ===== */
    lv_obj_t *hdr = make_transparent(s_page, 0, 0, UI_SCR_W - UI_PAD_X * 2, 28);

    /* 左：返回桌面药丸 */
    lv_obj_t *pill = ui_pill_create(hdr, 0, 0, LV_SIZE_CONTENT, 28,
                                    UI_COL_PILL, UI_COL_PILL);
    lv_obj_set_style_pad_left(pill, 10, 0);
    lv_obj_set_style_pad_right(pill, 10, 0);
    lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(pill, 4, 0);
    ui_icon_create(pill, 0, 0, &ui_icon_home, UI_COL_ACCENT);
    ui_label_create(pill, "桌面", UI_FONT_CJK_S, UI_COL_ACCENT);
    lv_obj_add_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(pill, btn_home_click_cb, LV_EVENT_CLICKED, NULL);
    guard_control(pill);
    lv_obj_align(pill, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *badge = ui_badge_create(hdr, 0, 0, "Hi-Fi Player",
                                      UI_COL_ACCENT, UI_COL_ACCENT_SOFT,
                                      UI_COL_ACCENT_LINE, 24, &s_lbl_badge);
    lv_obj_align(badge, LV_ALIGN_RIGHT_MID, 0, 0);
    if (s_lbl_badge) lv_label_set_long_mode(s_lbl_badge, LV_LABEL_LONG_DOT);

    ui_artwork_create(s_page, (UI_SCR_W - 2 * UI_PAD_X - UI_ART_SIZE) / 2, 36);
    lv_obj_t *swipe = make_transparent(s_page, 0, 36, UI_SCR_W - 2 * UI_PAD_X, UI_ART_SIZE);
    lv_obj_add_flag(swipe, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(swipe, player_swipe_cb, LV_EVENT_ALL, nullptr);

    /* ===== 3. 曲目信息区（居中） ===== */
    s_lbl_title = ui_label_create(s_page, "Night Line", UI_FONT_CJK_M, UI_COL_TEXT);
    lv_obj_set_height(s_lbl_title, UI_FONT_CJK_M->line_height);
    label_ellipsis(s_lbl_title, UI_SCR_W - UI_PAD_X * 2 - 20);
    lv_obj_set_style_text_align(s_lbl_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_lbl_title, LV_ALIGN_TOP_MID, 0, 252);

    /* 副行：艺术家 · 采样率/位深 */
    lv_obj_t *sub_row = make_transparent(s_page, 0, 0, UI_SCR_W - UI_PAD_X * 2 - 20, 22);
    lv_obj_set_flex_flow(sub_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(sub_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(sub_row, 6, 0);
    lv_obj_align_to(sub_row, s_lbl_title, LV_ALIGN_OUT_BOTTOM_MID, 0, 6);

    s_lbl_artist = ui_label_create(sub_row, "FakePod", UI_FONT_CJK_S, UI_COL_TEXT2);
    lv_obj_set_width(s_lbl_artist, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_lbl_artist, 224, 0);
    lv_obj_set_height(s_lbl_artist, UI_FONT_CJK_S->line_height);
    lv_label_set_long_mode(s_lbl_artist, LV_LABEL_LONG_DOT);

    lv_obj_t *dot = lv_obj_create(sub_row);
    lv_obj_remove_style_all(dot);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(dot, 4, 4);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, UI_COL_TEXT2, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dot, 0, 0);

    s_lbl_rate = ui_label_create(sub_row, "MP3", UI_FONT_SM, UI_COL_TEXT2);
    lv_obj_set_width(s_lbl_rate, LV_SIZE_CONTENT);
    lv_label_set_long_mode(s_lbl_rate, LV_LABEL_LONG_DOT);

    /* ===== 4. 进度区 ===== */
    lv_obj_t *prog = ui_progress_create(s_page, 6, 314,
                                        UI_SCR_W - UI_PAD_X * 2 - 12,
                                        &s_prog_fill, &s_prog_knob);
    lv_obj_add_flag(prog, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(prog, progress_tap_cb, LV_EVENT_CLICKED, NULL);
    guard_control(prog, true);

    s_lbl_time_cur = ui_label_create(s_page, "00:00", UI_FONT_TINY, UI_COL_TEXT2);
    label_ellipsis(s_lbl_time_cur, 80);
    lv_obj_align(s_lbl_time_cur, LV_ALIGN_TOP_LEFT, 6, 324);

    s_lbl_time_tot = ui_label_create(s_page, "00:16", UI_FONT_TINY, UI_COL_TEXT2);
    label_ellipsis(s_lbl_time_tot, 80);
    lv_obj_set_style_text_align(s_lbl_time_tot, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(s_lbl_time_tot, LV_ALIGN_TOP_RIGHT, -6, 324);

    /* ===== 5. 5 键控制区：[随机] [上一曲] [播放/暂停] [下一曲] [循环] ===== */
    lv_obj_t *ctrl = ui_surface_create(s_page, 0, 350, UI_SCR_W - UI_PAD_X * 2, 76, 38);
    lv_obj_set_style_bg_color(ctrl, UI_COL_TEXT, 0);
    lv_obj_set_style_bg_opa(ctrl, LV_OPA_10, 0);
    lv_obj_set_style_pad_hor(ctrl, 18, 0);
    lv_obj_set_flex_flow(ctrl, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ctrl, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* 1. 随机播放键 (42px) */
    s_btn_shuffle = ui_round_button_create(ctrl, 0, 0, 42, &ui_icon_shuffle, UI_COL_TEXT3,
                                           UI_COL_PILL, shuffle_click_cb, &s_img_shuffle);

    /* 2. 上一曲 (52px) */
    ui_round_button_create(ctrl, 0, 0, 52, &ui_icon_prev, UI_COL_TEXT,
                           UI_COL_PILL, prev_cb, NULL);


    s_btn_play = ui_round_button_create(ctrl, 0, 0, 68, &ui_icon_play, UI_COL_TEXT,
                                        UI_COL_ACCENT, btn_play_click_cb, &s_play_icon);
    lv_obj_set_style_bg_opa(s_btn_play, LV_OPA_10, 0);
    lv_img_set_zoom(s_play_icon, 320);

    /* 4. 下一曲 (52px) */
    ui_round_button_create(ctrl, 0, 0, 52, &ui_icon_next, UI_COL_TEXT,
                           UI_COL_PILL, next_cb, NULL);

    /* 5. 循环播放键 (42px) */
    s_btn_repeat = ui_round_button_create(ctrl, 0, 0, 42, &ui_icon_repeat, UI_COL_ACCENT,
                                          UI_COL_ACCENT_SOFT, repeat_click_cb, &s_img_repeat);
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(ctrl); ++i)
        guard_control(lv_obj_get_child(ctrl, i));

    update_mode_buttons();

    /* ===== 6. 居中浮动 HUD 胶囊（用于音量手势与模式切换） ===== */
    s_hud = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_hud);
    lv_obj_clear_flag(s_hud, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_hud, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_hud, 140, 116);
    lv_obj_set_style_radius(s_hud, 24, 0);
    lv_obj_set_style_bg_color(s_hud, UI_COL_CARD_BOT, 0);
    lv_obj_set_style_bg_opa(s_hud, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_hud, 1, 0);
    lv_obj_set_style_border_color(s_hud, UI_COL_ACCENT_LINE, 0);
    lv_obj_set_style_pad_all(s_hud, 14, 0);
    lv_obj_set_style_pad_row(s_hud, 6, 0);
    lv_obj_set_flex_flow(s_hud, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_hud, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_align(s_hud, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(s_hud, LV_OBJ_FLAG_HIDDEN);

    s_hud_icon = ui_icon_create(s_hud, 0, 0, &ui_icon_volume, UI_COL_ACCENT);
    s_lbl_hud  = ui_label_create(s_hud, "80%", UI_FONT_CJK_S, UI_COL_TEXT);
    label_ellipsis(s_lbl_hud, 120);
    lv_obj_set_style_text_align(s_lbl_hud, LV_TEXT_ALIGN_CENTER, 0);

    ui_gesture_hint_create(s_screen);

    return s_screen;
}

/* ---------------------------------------------------------------
 * 周期刷新（ui_manager 每 200ms 调用一次）
 * --------------------------------------------------------------- */
void ui_view_player_update(void)
{
    if (!s_screen) return;

    player_status_t st;
    player_get_status(&st);

    bool state_changed = s_last_state != (int)st.state;
    s_last_state = (int)st.state;
    bool idle = st.state == PLAYER_STATE_STOPPED && !st.current_path[0];
    if (!state_changed && !s_cover_path[0] && (idle || st.state == PLAYER_STATE_ERROR)) {
        ui_artwork_update("");
        return;
    }
    const void *icon = st.state == PLAYER_STATE_PLAYING ? &ui_icon_pause : &ui_icon_play;
    if (s_play_icon && lv_img_get_src(s_play_icon) != icon) {
        lv_img_set_src(s_play_icon,
                       (st.state == PLAYER_STATE_PLAYING) ? &ui_icon_pause : &ui_icon_play);
        lv_obj_center(s_play_icon);
    }

    bool has_track = (st.state != PLAYER_STATE_STOPPED &&
                      st.state != PLAYER_STATE_ERROR && st.current_path[0]);

    /* 2. 格式徽标 / 曲名 / 副行 */
    if (has_track && (state_changed || strcmp(st.current_path, s_cover_path) != 0)) {
        char khz[24];
        fmt_khz(khz, sizeof(khz), st.track_info.fmt.sample_rate);

        if (s_lbl_badge) {
            lv_label_set_text(s_lbl_badge, decoder_type_name(st.track_info));
        }

        ui_track_labels(s_lbl_title, s_lbl_artist, st.current_path);
        if (s_lbl_rate) {
            char rate[64];
            if (st.track_info.is_dop_dsd) {
                snprintf(rate, sizeof(rate), "DoP %s", khz);
            } else {
                snprintf(rate, sizeof(rate), "%s / %dbit", khz, (int)st.track_info.fmt.bits_per_sample);
            }
            lv_label_set_text(s_lbl_rate, rate);
        }

    } else if (!has_track && (state_changed || s_cover_path[0])) {
        const bool failed = st.state == PLAYER_STATE_ERROR;
        if (s_lbl_badge) lv_label_set_text(s_lbl_badge, failed ? "ERROR" : "Hi-Fi Player");
        if (s_lbl_title) lv_label_set_text(s_lbl_title, failed ? "播放失败" : idle ? "Night Line" : "未在播放");
        if (s_lbl_artist) lv_label_set_text(s_lbl_artist, idle ? "FakePod" : "FAKE POD NANO");
        if (s_lbl_rate)   lv_label_set_text(s_lbl_rate, idle ? "MP3" : "CS43131");
    }

    /* 3. 进度条 + 已播/总时长 */
    uint32_t total = has_track ? st.total_time_sec : (idle ? 16 : 0);
    uint32_t cur   = has_track ? st.current_time_sec : 0;
    int pct = total ? (int)((uint64_t)cur * 100u / total) : 0;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (pct != s_last_pct) {
        ui_progress_set_percent(s_prog_fill, s_prog_knob, pct);
        s_last_pct = pct;
    }

    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%02lu:%02lu",
             (unsigned long)(cur / 60u), (unsigned long)(cur % 60u));
    if (s_lbl_time_cur && strcmp(lv_label_get_text(s_lbl_time_cur), tbuf)) lv_label_set_text(s_lbl_time_cur, tbuf);

    snprintf(tbuf, sizeof(tbuf), "%02lu:%02lu",
             (unsigned long)(total / 60u), (unsigned long)(total % 60u));
    if (s_lbl_time_tot && strcmp(lv_label_get_text(s_lbl_time_tot), tbuf)) lv_label_set_text(s_lbl_time_tot, tbuf);

    const char *path = has_track ? st.current_path : "";
    if (strcmp(path, s_cover_path)) snprintf(s_cover_path, sizeof(s_cover_path), "%s", path);
    ui_artwork_update(path);
}
