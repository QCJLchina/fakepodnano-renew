/**
 * 两种字号优先使用界面子集，缺字时共享 16×16 点阵。
 * 后备覆盖 U+3000–9FFF、U+F900–FAFF、U+FF01–FF60。
 */

#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

LV_FONT_DECLARE(ui_font_cjk_16);
LV_FONT_DECLARE(ui_font_cjk_20);

#ifdef __cplusplus
}
#endif
