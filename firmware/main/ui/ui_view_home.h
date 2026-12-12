#pragma once

#include "lvgl.h"

/**
 * @brief 创建桌面主页
 * @return 页面对象（作为 LVGL screen 使用）
 */
lv_obj_t* ui_view_home_create(void);

/**
 * @brief 周期刷新主页动态数据（时钟 / 当前曲目）
 */
void ui_view_home_update(void);
