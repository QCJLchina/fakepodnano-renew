#pragma once

#include "lvgl.h"
#include "ui_fonts.h"
#include "ui_icons.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_COL_BG             lv_color_hex(0x201F13)
#define UI_COL_ACCENT         lv_color_hex(0xFFF2C5)
#define UI_COL_ACCENT_SOFT    lv_color_hex(0x777155)
#define UI_COL_ACCENT_LINE    lv_color_hex(0x948D71)
#define UI_COL_INK            lv_color_hex(0x242318)
#define UI_COL_TEXT           lv_color_hex(0xFFFEF8)
#define UI_COL_TEXT2          lv_color_hex(0xE3E1D6)
#define UI_COL_TEXT3          lv_color_hex(0xC3BFAF)
#define UI_COL_CARD_TOP       lv_color_hex(0x777568)
#define UI_COL_CARD_BOT       lv_color_hex(0x24231E)
#define UI_COL_SURFACE        lv_color_hex(0x46453D)
#define UI_COL_LIST           lv_color_hex(0x191910)
#define UI_COL_LIST_CARD      lv_color_hex(0x303025)
#define UI_COL_LIST_EDGE      lv_color_hex(0x494836)
#define UI_COL_SURFACE_LINE   lv_color_hex(0x6A695E)
#define UI_COL_TRACK          lv_color_hex(0x888676)
#define UI_COL_OPTION         lv_color_hex(0x191913)
#define UI_COL_PILL           lv_color_hex(0x494840)
#define UI_COL_PRESSED        lv_color_hex(0x938E79)
#define UI_COL_FILES_BG       lv_color_hex(0x686757)
#define UI_COL_FILES_FG       UI_COL_TEXT
#define UI_COL_USB_FG         UI_COL_TEXT
#define UI_ART_SIZE           196
#define UI_REFLECTION_H       54

/* ------------------------------------------------------------------
 * 字体令牌
 * ------------------------------------------------------------------ */
#define UI_FONT_TINY          (&lv_font_montserrat_12)  /* 11~12px 拉丁小字 */
#define UI_FONT_SM            (&lv_font_montserrat_16)  /* 13~16px 拉丁 */
#define UI_FONT_MD            (&lv_font_montserrat_20)  /* 17~20px 拉丁 */
#define UI_FONT_LG            (&lv_font_montserrat_24)  /* 24px 拉丁 */
#define UI_FONT_XL            (&lv_font_montserrat_32)
#define UI_FONT_HUGE          (&lv_font_montserrat_48)
#define UI_FONT_CJK_S         (&ui_font_cjk_16)         /* 中文正文 */
#define UI_FONT_CJK_M         (&ui_font_cjk_20)         /* 中文标题 */

/* ------------------------------------------------------------------
 * 尺寸令牌
 * ------------------------------------------------------------------ */
#define UI_SCR_W              460
#define UI_SCR_H              460
#define UI_PAD_X              18   /* 页面左右内边距 */
#define UI_PAD_Y              14   /* 页面上下内边距 */
#define UI_STATUS_H           24   /* 状态栏高度 */
#define UI_CARD_RADIUS        28
#define UI_ICON_TILE          52
#define UI_ICON_TILE_RADIUS   26
#define UI_SURFACE_RADIUS     18
#define UI_LIST_GAP           8
#define UI_HINT_W             60
#define UI_HINT_H             4

/* ------------------------------------------------------------------
 * 页面骨架
 * ------------------------------------------------------------------ */

lv_obj_t* ui_screen_create(void);
void ui_backdrop_apply(lv_obj_t *screen);
void ui_list_backdrop(lv_obj_t *screen);
void ui_artwork_create(lv_obj_t *parent, int x, int y);
void ui_artwork_update(const char *path);
void ui_track_labels(lv_obj_t *title, lv_obj_t *artist, const char *path);

lv_obj_t* ui_page_create(lv_obj_t *parent);

/** 底部手势提示条（60x4 圆角，居中，距底 6px） */
lv_obj_t* ui_gesture_hint_create(lv_obj_t *parent);

/* ------------------------------------------------------------------
 * 基础控件
 * ------------------------------------------------------------------ */

/** 文本标签（默认左对齐、不换行、透明背景） */
lv_obj_t* ui_label_create(lv_obj_t *parent, const char *txt,
                          const lv_font_t *font, lv_color_t color);

/** 把标签改成右对齐（用于状态栏右侧一组信息） */
void ui_label_align_right(lv_obj_t *lbl);

lv_obj_t* ui_card_create(lv_obj_t *parent, int x, int y, int w, int h);

lv_obj_t* ui_surface_create(lv_obj_t *parent, int x, int y, int w, int h, int radius);

/** 圆角药丸底（导航返回、徽标等） */
lv_obj_t* ui_pill_create(lv_obj_t *parent, int x, int y, int w, int h,
                         lv_color_t bg, lv_color_t border);

lv_obj_t* ui_scroll_column_create(lv_obj_t *parent, int x, int y, int w, int h, int gap);

void ui_press_feedback(lv_obj_t *obj);

/* ------------------------------------------------------------------
 * 图标
 * ------------------------------------------------------------------ */

lv_obj_t* ui_icon_tile_create(lv_obj_t *parent, int x, int y, int size, int radius,
                              const lv_img_dsc_t *icon, lv_color_t bg, lv_color_t fg);

/** 纯图标（白色字形，用 recolor 上色；color 传 UI_COL_TEXT 即白色） */
lv_obj_t* ui_icon_create(lv_obj_t *parent, int x, int y,
                         const lv_img_dsc_t *icon, lv_color_t color);

/* ------------------------------------------------------------------
 * 复合控件
 * ------------------------------------------------------------------ */

/**
 * 主页顶部状态栏（左侧时间，右侧 CS43131 / VOL xx% / ⚡ xx%）
 * @param out_clock 返回时间 label
 * @param out_vol   返回 "VOL xx%" label
 * @param out_bat   返回电池 label
 */
lv_obj_t* ui_home_status_bar_create(lv_obj_t *parent,
                                    lv_obj_t **out_clock,
                                    lv_obj_t **out_vol,
                                    lv_obj_t **out_bat);

/**
 * 子页面导航头：左侧"返回"药丸（含 home 图标 + 文字）+ 标题。
 * 返回导航头容器；标题 label 通过 out_title 返回（可为 NULL）。
 */
lv_obj_t* ui_nav_header_create(lv_obj_t *parent, int y,
                               const char *back_text, const char *title,
                               lv_event_cb_t back_cb, lv_obj_t **out_title);

/**
 * 档位按钮（设置页 6 档亮度 / 自动息屏档位等）
 * @param active 是否高亮（强调色实心黑字）
 */
lv_obj_t* ui_option_pill_create(lv_obj_t *parent, int x, int y, int w, int h,
                                const char *txt, bool active,
                                lv_event_cb_t on_click);

/** 把档位按钮切到高亮/非高亮外观 */
void ui_option_pill_set_active(lv_obj_t *pill, bool active);

/**
 * 圆形按钮（播放页上一曲/播放暂停/下一曲）
 * @param d 直径（原型：副键 58，主键 72）
 */
lv_obj_t* ui_round_button_create(lv_obj_t *parent, int x, int y, int d,
                                 const lv_img_dsc_t *icon, lv_color_t icon_color,
                                 lv_color_t bg, lv_event_cb_t cb,
                                 lv_obj_t **out_icon);

/**
 * 小徽标药丸（如播放页 "FLAC 96kHz 24bit"、声卡页 "USB DAC 384k/32bit"）
 * 原型：11px 粗体、带同色 30% 描边和 12% 底。
 */
lv_obj_t* ui_badge_create(lv_obj_t *parent, int x, int y, const char *txt,
                          lv_color_t fg, lv_color_t bg, lv_color_t border,
                          int h, lv_obj_t **out_label);

/**
 * 细进度条（滑块可选）。返回 bg 对象；fill 与 knob 通过 out 参数返回。
 * 原型：槽 6px 圆角 #2C2C2E，填充强调色，滑块白色 16px 圆点。
 */
lv_obj_t* ui_progress_create(lv_obj_t *parent, int x, int y, int w,
                             lv_obj_t **out_fill, lv_obj_t **out_knob);

/** 设置进度条填充比例 0~100（同步移动滑块） */
void ui_progress_set_percent(lv_obj_t *fill, lv_obj_t *knob, int percent);

#ifdef __cplusplus
}
#endif
