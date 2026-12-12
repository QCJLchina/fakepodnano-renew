#include "ui_view_home.h"

#include "ui_manager.h"
#include "ui_theme.h"
#include "ui_view_files.h"

#include "audio_pipeline.h"
#include "battery_service.h"
#include "player_service.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* ---------------------------------------------------------------
 * 页面内对象
 * --------------------------------------------------------------- */
static lv_obj_t *s_screen      = NULL;
static lv_obj_t *s_lbl_clock   = NULL;  /* 状态栏左：时间 */
static lv_obj_t *s_lbl_vol     = NULL;  /* 状态栏右：VOL nn% */
static lv_obj_t *s_lbl_bat     = NULL;  /* 状态栏右：nn%（⚡ 由状态栏控件画） */
static lv_obj_t *s_caption     = NULL;
static lv_obj_t *s_lbl_now     = NULL;
static lv_obj_t *s_lbl_artist  = NULL;
static lv_obj_t *s_lbl_touch   = NULL;  /* 触摸未就绪提示（次级灰小字） */


/* ---------------------------------------------------------------
 * 卡片点击回调
 * --------------------------------------------------------------- */
static void card_playing_cb(lv_event_t *e)
{
    (void)e;
    ui_switch_view(UI_VIEW_PLAYER);
}

static void card_files_cb(lv_event_t *e)
{
    (void)e;
    ui_view_files_enter();              /* 重置到 TF 卡根目录并刷新列表 */
    ui_switch_view(UI_VIEW_FILES);
}

static void card_uac_cb(lv_event_t *e)
{
    (void)e;
    ui_switch_view(UI_VIEW_USB_MODE);   /* USB 模式：DAC 声卡 / U 盘 */
}

static void card_settings_cb(lv_event_t *e)
{
    (void)e;
    ui_switch_view(UI_VIEW_SETTINGS);
}

static void shortcut(lv_obj_t *dock, int column, const lv_img_dsc_t *icon,
                     const char *title, lv_event_cb_t action)
{
    lv_obj_t *button = lv_obj_create(dock);
    lv_obj_remove_style_all(button);
    lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(button, 138, 100);
    lv_obj_set_pos(button, 4 + column * 138, 4);
    lv_obj_set_style_radius(button, 26, 0);
    lv_obj_set_style_bg_color(button, UI_COL_TEXT, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_20, LV_STATE_PRESSED);
    lv_obj_add_event_cb(button, action, LV_EVENT_CLICKED, NULL);
    lv_obj_t *img = ui_icon_create(button, 0, 0, icon, UI_COL_TEXT);
    lv_obj_align(img, LV_ALIGN_CENTER, 0, -15);
    lv_obj_t *label = ui_label_create(button, title, UI_FONT_CJK_S, UI_COL_TEXT);
    lv_obj_align(label, LV_ALIGN_CENTER, 0, 18);
}

lv_obj_t* ui_view_home_create(void)
{
    s_screen = ui_screen_create();
    ui_home_status_bar_create(s_screen, &s_lbl_clock, &s_lbl_vol, &s_lbl_bat);

    lv_obj_t *hero = lv_obj_create(s_screen);
    lv_obj_remove_style_all(hero);
    lv_obj_clear_flag(hero, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(hero, UI_PAD_X, 56);
    lv_obj_set_size(hero, 424, 260);
    lv_obj_add_event_cb(hero, card_playing_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_radius(hero, 24, 0);
    lv_obj_set_style_bg_color(hero, UI_COL_TEXT, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(hero, LV_OPA_10, LV_STATE_PRESSED);
    ui_artwork_create(hero, 4, 10);
    s_caption = ui_label_create(hero, "播放器", UI_FONT_CJK_S, UI_COL_TEXT2);
    lv_obj_set_pos(s_caption, 224, 37);
    s_lbl_now = ui_label_create(hero, "Night Line", UI_FONT_LG, UI_COL_TEXT);
    lv_obj_set_size(s_lbl_now, 198, 32);
    lv_label_set_long_mode(s_lbl_now, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(s_lbl_now, 224, 70);
    s_lbl_artist = ui_label_create(hero, "FakePod  /  0:16", UI_FONT_CJK_S, UI_COL_TEXT2);
    lv_obj_set_size(s_lbl_artist, 196, UI_FONT_CJK_S->line_height);
    lv_label_set_long_mode(s_lbl_artist, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(s_lbl_artist, 224, 111);
    lv_obj_t *open = ui_pill_create(hero, 224, 150, 66, 40, UI_COL_CARD_TOP, UI_COL_TEXT);
    lv_obj_clear_flag(open, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(open, LV_OPA_30, 0);
    lv_obj_center(ui_label_create(open, LV_SYMBOL_RIGHT, UI_FONT_MD, UI_COL_TEXT));

    lv_obj_t *dock = ui_surface_create(s_screen, UI_PAD_X, 318, 424, 110, 34);
    lv_obj_set_style_bg_color(dock, UI_COL_TEXT, 0);
    lv_obj_set_style_bg_opa(dock, LV_OPA_10, 0);
    shortcut(dock, 0, &ui_icon_folder, "音乐目录", card_files_cb);
    shortcut(dock, 1, &ui_icon_headset, "USB DAC", card_uac_cb);
    shortcut(dock, 2, &ui_icon_gear, "系统设置", card_settings_cb);

    /* 底部手势提示条（60x4，居中，距底 6px） */
    ui_gesture_hint_create(s_screen);

    /* 触摸未就绪提示：底部一行次级灰小字（现场没有串口时也能一眼看出来） */
    s_lbl_touch = ui_label_create(s_screen, "触摸未就绪 / 仅显示", UI_FONT_CJK_S, UI_COL_TEXT3);
    lv_obj_set_width(s_lbl_touch, UI_SCR_W - UI_PAD_X * 2);
    lv_label_set_long_mode(s_lbl_touch, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_lbl_touch, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_lbl_touch, LV_ALIGN_BOTTOM_MID, 0, -(UI_HINT_H + 8));
    lv_obj_add_flag(s_lbl_touch, LV_OBJ_FLAG_HIDDEN);

    return s_screen;
}

/* ---------------------------------------------------------------
 * 周期刷新（ui_manager 每 200ms 调用一次）
 * --------------------------------------------------------------- */
void ui_view_home_update(void)
{
    if (!s_screen) return;

    /* 触摸状态：没就绪时显示底部灰字提示 */
    if (s_lbl_touch) {
        if (ui_touch_ok()) {
            lv_obj_add_flag(s_lbl_touch, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(s_lbl_touch, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* 时钟：未校时（1970 那一档）显示 --:-- */
    if (s_lbl_clock) {
        time_t now = time(NULL);
        struct tm tm_info;
        char buf[8];
        if (now > 1600000000 && localtime_r(&now, &tm_info)) {
            strftime(buf, sizeof(buf), "%H:%M", &tm_info);
        } else {
            snprintf(buf, sizeof(buf), "--:--");
        }
        if (strcmp(lv_label_get_text(s_lbl_clock), buf)) lv_label_set_text(s_lbl_clock, buf);
    }

    /* 音量：audio_pipeline 的真实音量，变化时才刷新 label */
    if (s_lbl_vol) {
        static int last_vol = -1;
        int vol = (int)audio_pipeline_get_volume();
        if (vol < 0) vol = 0;
        if (vol > 100) vol = 100;
        if (vol != last_vol) {
            char buf[16];
            last_vol = vol;
            snprintf(buf, sizeof(buf), "VOL %d%%", vol);
            lv_label_set_text(s_lbl_vol, buf);
        }
    }

    /* 电量：ADC 读取有开销，首次立即读一次、之后每 5 秒一次（25 x 200ms） */
    if (s_lbl_bat) {
        static int bat_tick = 25;
        static int last_bat = -2;
        if (++bat_tick >= 25) {
            bat_tick = 0;
            int pct = battery_percent();
            if (pct < 0 || pct > 100) pct = -1;
            if (pct != last_bat) {
                char buf[16];
                last_bat = pct;
                if (pct >= 0) {
                    snprintf(buf, sizeof(buf), "%d%%", pct);   /* ⚡ 符号由状态栏控件画 */
                } else {
                    snprintf(buf, sizeof(buf), "--");
                }
                lv_label_set_text(s_lbl_bat, buf);
            }
        }
    }

    player_status_t st;
    player_get_status(&st);
    bool idle = st.state == PLAYER_STATE_STOPPED || st.state == PLAYER_STATE_ERROR || !st.current_path[0];
    const char *path = idle ? "" : st.current_path;
    ui_artwork_update(path);
    const char *state = st.state == PLAYER_STATE_PLAYING ? "正在播放" :
                        st.state == PLAYER_STATE_PAUSED ? "暂停" : "播放器";
    if (strcmp(lv_label_get_text(s_caption), state)) lv_label_set_text(s_caption, state);
    static char previous[PLAYER_PATH_SIZE];
    if (!strcmp(path, previous)) return;
    snprintf(previous, sizeof(previous), "%s", path);
    lv_obj_set_style_text_font(s_lbl_now, idle ? UI_FONT_LG : UI_FONT_CJK_M, 0);
    if (idle) {
        lv_label_set_text(s_lbl_now, "Night Line");
        lv_label_set_text(s_lbl_artist, "FakePod  /  0:16");
    } else {
        ui_track_labels(s_lbl_now, s_lbl_artist, path);
    }
}
