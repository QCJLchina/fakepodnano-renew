/**
 * FAKE_POD_NANO 全新 UI 管理器实现 (LVGL 8.3+)
 */

#include "ui_manager.h"
#include "ui_view_player.h"
#include "ui_view_uac.h"
#include "ui_view_home.h"
#include "ui_view_files.h"
#include "ui_view_settings.h"
#include "ui_view_usbmode.h"
#include "usb_uac_service.h"
#include "esp_lcd_panel_ops.h"
#include "esp_system.h"
#include "lcd_co5300.h"
#include "board_config.h"
#include "board.h"
#include "esp_lcd_touch_cst820.h"

#include <stdio.h>
#include <atomic>
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"

static const char *TAG = "UI_MGR";

#define LVGL_BUF_LINES 28

static SemaphoreHandle_t s_lvgl_mux = NULL;
static lv_disp_drv_t s_disp_drv;
static lv_disp_draw_buf_t s_disp_buf;
static esp_lcd_panel_handle_t s_panel_handle = NULL;
static esp_lcd_touch_handle_t s_touch_handle = NULL;
static bool s_touch_ok = false;
static volatile uint32_t s_flush_cnt = 0;  /* flush 次数，用于 UI 心跳诊断 */
static bool s_flush_needs_te = true;   /* 本刷新周期的第一块数据是否还等着对齐 TE */

static lv_obj_t *s_screen_home = NULL;
static lv_obj_t *s_screen_player = NULL;
static lv_obj_t *s_screen_uac = NULL;
static lv_obj_t *s_screen_files = NULL;
static lv_obj_t *s_screen_settings = NULL;
static lv_obj_t *s_screen_usb_mode = NULL;
static ui_view_type_t s_current_view = UI_VIEW_HOME;

/* 背光 / 自动息屏状态 */
static int s_bright_pct = 100;
static int s_auto_off_sec = 30;
static int64_t s_last_activity_us = 0;
static std::atomic<bool> s_disp_on{true};
static bool s_wait_release = false;
static bool s_touch_down = false;
static lv_indev_t *s_pointer = nullptr;

static bool valid_timeout(int sec)
{
    return sec == 0 || sec == 30 || sec == 60 || sec == 180;
}

static void load_display_settings()
{
    nvs_handle_t handle;
    if (nvs_open("display", NVS_READONLY, &handle) != ESP_OK) return;
    uint8_t value;
    if (nvs_get_u8(handle, "timeout", &value) == ESP_OK && valid_timeout(value)) s_auto_off_sec = value;
    if (nvs_get_u8(handle, "brightness", &value) == ESP_OK && value >= 10 && value <= 100) s_bright_pct = value;
    nvs_close(handle);
}

static void save_display_setting(const char *key, uint8_t value)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open("display", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(handle, key, value);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK) ESP_LOGW(TAG, "Display setting %s: %s", key, esp_err_to_name(result));
}

/* ---------------------------------------------------------------
 * 线程安全保护
 * --------------------------------------------------------------- */
bool ui_lock(uint32_t timeout_ms)
{
    if (!s_lvgl_mux) return false;
    TickType_t ticks = (timeout_ms == 0xFFFFFFFF) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTake(s_lvgl_mux, ticks) == pdTRUE;
}

void ui_unlock(void)
{
    if (s_lvgl_mux) {
        xSemaphoreGive(s_lvgl_mux);
    }
}

bool ui_touch_ok(void)
{
    return s_touch_ok;
}

void ui_set_backlight_pct(int pct)
{
    if (pct < 10) pct = 10;
    if (pct > 100) pct = 100;
    if (pct == s_bright_pct) return;
    if (s_disp_on && lcd_set_brightness(s_panel_handle, (uint8_t)(pct * 255 / 100)) != ESP_OK) return;
    s_bright_pct = pct;
    save_display_setting("brightness", pct);
}

int ui_get_backlight_pct(void)
{
    return s_bright_pct;
}

void ui_set_auto_off_sec(int sec)
{
    if (!valid_timeout(sec) || sec == s_auto_off_sec) return;
    s_auto_off_sec = sec;
    s_last_activity_us = esp_timer_get_time();
    save_display_setting("timeout", sec);
}

int ui_get_auto_off_sec(void)
{
    return s_auto_off_sec;
}

bool ui_display_is_on(void)
{
    return s_disp_on.load();
}

bool ui_display_wake(void)
{
    s_last_activity_us = esp_timer_get_time();
    if (s_disp_on) return false;
    if (esp_lcd_panel_disp_on_off(s_panel_handle, true) != ESP_OK) return true;
    s_disp_on = true;
    lcd_set_brightness(s_panel_handle, (uint8_t)(s_bright_pct * 255 / 100));
    s_wait_release = true;
    lv_obj_invalidate(lv_scr_act());
    ESP_LOGI(TAG, "Display on, brightness=%d%%", s_bright_pct);
    return true;
}

void ui_display_off(void)
{
    if (!s_disp_on || !s_panel_handle) return;
    if (lcd_wait_bitmap(LCD_FLUSH_TIMEOUT_MS) != ESP_OK ||
        esp_lcd_panel_disp_on_off(s_panel_handle, false) != ESP_OK) {
        ESP_LOGW(TAG, "Display off failed");
        return;
    }
    s_disp_on = false;
    s_wait_release = s_touch_down;
    if (s_pointer) lv_indev_reset(s_pointer, nullptr);
    ESP_LOGI(TAG, "Display off, flush=%u", (unsigned)s_flush_cnt);
}

ui_view_type_t ui_get_current_view(void)
{
    return s_current_view;
}

/* ---------------------------------------------------------------
 * LVGL 驱动回调对接
 * --------------------------------------------------------------- */
static void lvgl_wait_cb(lv_disp_drv_t *drv)
{
    for (int retry = 0; ; ++retry) {
        esp_err_t result = lcd_wait_bitmap(LCD_FLUSH_TIMEOUT_MS);
        if (result == ESP_OK) break;
        if (retry == 0) ESP_LOGW(TAG, "LCD DMA timeout");
        if (retry >= 9) ESP_ERROR_CHECK(result);
    }
    lv_disp_flush_ready(drv);
}

static void lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map)
{
    if (s_flush_needs_te) {
        s_flush_needs_te = false;
        if (lcd_te_sync_enabled()) {
            lcd_wait_te(LCD_TE_TIMEOUT_MS);
        }
    }

    esp_err_t result = lcd_submit_bitmap(area->x1, area->y1, area->x2 + 1, area->y2 + 1, color_map);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "LCD submit failed: %s", esp_err_to_name(result));
        lv_disp_flush_ready(drv);
        return;
    }
    const bool last = lv_disp_flush_is_last(drv);
    if (last || !drv->draw_buf->buf2) lvgl_wait_cb(drv);
    s_flush_cnt++;
}

/* 每个刷新周期开始（此时只做 CPU 渲染、还没碰面板）→ 标记"下一块 flush 要等 TE"。
 * TE 未接线时 lcd_wait_te() 会自动降级，这里不必额外判断。 */
static void lvgl_render_start_cb(lv_disp_drv_t *drv)
{
    (void)drv;
    s_flush_needs_te = true;
}

static void lvgl_rounder_cb(lv_disp_drv_t *disp_drv, lv_area_t *area)
{
    /* 对齐到偶数像素，符合 QSPI AMOLED 传输特性 */
    area->x1 = (area->x1 >> 1) << 1;
    area->y1 = (area->y1 >> 1) << 1;
    area->x2 = ((area->x2 >> 1) << 1) + 1;
    area->y2 = ((area->y2 >> 1) << 1) + 1;
}

static bool read_touch(uint16_t *x, uint16_t *y)
{
    if (!s_touch_handle || esp_lcd_touch_read_data(s_touch_handle) != ESP_OK) return false;
    uint8_t count = 0;
    s_touch_down = esp_lcd_touch_get_coordinates(s_touch_handle, x, y, NULL, &count, 1) && count;
    if (!s_touch_down) s_wait_release = false;
    return s_touch_down && !s_wait_release;
}

static void lvgl_touch_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    uint16_t touch_x, touch_y;
    if (read_touch(&touch_x, &touch_y)) {
        s_last_activity_us = esp_timer_get_time();
        data->point.x = touch_x;
        data->point.y = touch_y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

static void lvgl_tick_timer_cb(void *arg)
{
    lv_tick_inc(2);
}

/* ---------------------------------------------------------------
 * LVGL 周期性渲染与定时任务线程
 * --------------------------------------------------------------- */
static void lvgl_task(void *arg)
{
    ESP_LOGI(TAG, "LVGL 渲染引擎任务已启动 (Core 0)");

    int64_t last_update_us = 0;
    int64_t last_hb_us = 0;
    while (1) {
        uint32_t delay_ms = 10;
        if (ui_lock(100)) {
            if (!s_disp_on) {
                uint16_t touch_x, touch_y;
                if (read_touch(&touch_x, &touch_y)) ui_display_wake();
                last_update_us = 0;
            }
            if (s_disp_on) delay_ms = lv_timer_handler();
            else delay_ms = 30;

            /* UI 存活心跳：区分「UI 线程卡死」和「只是慢」 */
            int64_t now_us = esp_timer_get_time();
            if (now_us - last_hb_us > 5000000) {
                last_hb_us = now_us;
                ESP_LOGI(TAG, "UI 心跳: flush=%u 内部堆=%uKB 总堆=%uKB",
                         (unsigned)s_flush_cnt,
                         (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                         (unsigned)(esp_get_free_heap_size() / 1024));
            }

            /* 每 200ms 刷新当前前台页面的状态数据 */
            if (s_disp_on && now_us - last_update_us >= 200000) {
                last_update_us = now_us;
                if (s_current_view == UI_VIEW_HOME) {
                    ui_view_home_update();
                } else if (s_current_view == UI_VIEW_PLAYER) {
                    ui_view_player_update();
                } else if (s_current_view == UI_VIEW_UAC) {
                    ui_view_uac_update();
                } else if (s_current_view == UI_VIEW_FILES) {
                    ui_view_files_update();
                } else if (s_current_view == UI_VIEW_SETTINGS) {
                    ui_view_settings_update();
                } else if (s_current_view == UI_VIEW_USB_MODE) {
                    ui_view_usbmode_update();
                }

                /* 自动息屏：超时后关闭显示，触摸点亮 */
                if (s_auto_off_sec > 0 && s_disp_on &&
                    (esp_timer_get_time() - s_last_activity_us) > (int64_t)s_auto_off_sec * 1000000LL) {
                    ui_display_off();
                }
            }

            ui_unlock();
        }
        if (delay_ms < 1) delay_ms = 1;
        if (delay_ms > 50) delay_ms = 50;
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

/* 定时重启回调（离开 DAC 页释放 USB 声卡用） */
static void ui_restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

/* ---------------------------------------------------------------
 * UI 切换
 * --------------------------------------------------------------- */
void ui_switch_view(ui_view_type_t view)
{
    /* 只允许在 LVGL 上下文内调用（控件事件回调 / lvgl_task 内）。
     * 那时 LVGL 互斥锁已由调用方持有，这里不能再 ui_lock ——
     * FreeRTOS 普通互斥量不允许同任务重入，重入会直接失败，切页静默失效。 */
    /* 离开 USB DAC 页面：TinyUSB 无法卸载声卡，占用的 USB 只能靠重启释放。
     * 只要声卡已启动且目标不是 UAC 页，一律安排重启（不依赖旧视图状态）。 */
    if (view != UI_VIEW_UAC && usb_uac_service_is_started()) {
        ESP_LOGW(TAG, "离开 DAC 页面：声卡占用 USB 无法卸载，0.8 秒后自动重启");
        static esp_timer_handle_t s_restart_timer = NULL;
        if (!s_restart_timer) {
            const esp_timer_create_args_t targs = { .callback = ui_restart_cb, .name = "ui_restart" };
            if (esp_timer_create(&targs, &s_restart_timer) == ESP_OK) {
                esp_timer_start_once(s_restart_timer, 800000ULL);
            } else {
                ESP_LOGE(TAG, "创建重启定时器失败，立即重启");
                esp_restart();
            }
        }
    }

    s_current_view = view;
    s_last_activity_us = esp_timer_get_time();
    if (view == UI_VIEW_HOME && s_screen_home) {
        lv_scr_load(s_screen_home);
        ui_view_home_update();
    } else if (view == UI_VIEW_PLAYER && s_screen_player) {
        lv_scr_load(s_screen_player);
        ui_view_player_update();
    } else if (view == UI_VIEW_UAC && s_screen_uac) {
        lv_scr_load(s_screen_uac);
    } else if (view == UI_VIEW_FILES && s_screen_files) {
        lv_scr_load(s_screen_files);
    } else if (view == UI_VIEW_SETTINGS && s_screen_settings) {
        lv_scr_load(s_screen_settings);
    } else if (view == UI_VIEW_USB_MODE && s_screen_usb_mode) {
        lv_scr_load(s_screen_usb_mode);
    }
}

/* ---------------------------------------------------------------
 * UI 管理器初始化
 * --------------------------------------------------------------- */
esp_err_t ui_manager_init(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io)
{
    ESP_LOGI(TAG, "正在初始化 UI 管理器与 LVGL 8.4...");

    s_panel_handle = panel;
    load_display_settings();
    lcd_set_brightness(panel, (uint8_t)(s_bright_pct * 255 / 100));
    s_lvgl_mux = xSemaphoreCreateMutex();

    /* 1. 初始化 LVGL 库 */
    lv_init();

    size_t buf_size = LCD_H_RES * LVGL_BUF_LINES * sizeof(lv_color_t);
    lv_color_t *buf1 = (lv_color_t*)heap_caps_malloc(buf_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf1) {
        ESP_LOGE(TAG, "内部 DMA 分配 LVGL 渲染缓冲区失败 (%u 字节)！", (unsigned)buf_size);
        return ESP_ERR_NO_MEM;
    }
    auto *buf2 = (lv_color_t*)heap_caps_malloc(buf_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf2) ESP_LOGW(TAG, "LCD using single DMA buffer");
    lv_disp_draw_buf_init(&s_disp_buf, buf1, buf2, LCD_H_RES * LVGL_BUF_LINES);

    /* 3. 注册显示设备驱动 */
    lv_disp_drv_init(&s_disp_drv);
    s_disp_drv.hor_res = LCD_H_RES;
    s_disp_drv.ver_res = LCD_V_RES;
    s_disp_drv.flush_cb = lvgl_flush_cb;
    s_disp_drv.wait_cb = lvgl_wait_cb;
    s_disp_drv.rounder_cb = lvgl_rounder_cb;
    s_disp_drv.render_start_cb = lvgl_render_start_cb;   /* 每帧开始前对齐 TE/vblank */
    s_disp_drv.draw_buf = &s_disp_buf;
    s_disp_drv.user_data = panel;
    lv_disp_t *disp = lv_disp_drv_register(&s_disp_drv);

    /* 4. 注册触控驱动 (CST820) */
    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_cfg = ESP_LCD_TOUCH_IO_I2C_CST820_CONFIG();
    tp_io_cfg.scl_speed_hz = TOUCH_I2C_CLK_HZ;
    /* 传 i2c_master_bus_handle_t 才会走 V2（新 I2C 驱动，复用 board_init 建的总线）；
       传端口号强转 esp_lcd_i2c_bus_handle_t 会落到 V1（旧驱动），
       旧驱动的启动冲突检查发现新驱动存在就 abort()，导致开机崩溃重启。 */
    esp_err_t tp_err = ESP_ERR_INVALID_STATE;
    if (!board_i2c_bus_get()) {
        ESP_LOGE(TAG, "I2C 总线未初始化，触摸不可用");
    } else {
        tp_err = esp_lcd_new_panel_io_i2c(board_i2c_bus_get(), &tp_io_cfg, &tp_io);
        if (tp_err != ESP_OK) {
            ESP_LOGE(TAG, "触摸 panel IO 创建失败: %s", esp_err_to_name(tp_err));
        }
    }

    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = LCD_H_RES,
        .y_max = LCD_V_RES,
        .rst_gpio_num = (gpio_num_t)TOUCH_PIN_RST,
        .int_gpio_num = (gpio_num_t)TOUCH_PIN_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    if (tp_io) {
        tp_err = esp_lcd_touch_new_i2c_cst820(tp_io, &tp_cfg, &s_touch_handle);
        if (tp_err != ESP_OK) {
            ESP_LOGE(TAG, "CST820 触摸驱动初始化失败: %s", esp_err_to_name(tp_err));
            s_touch_handle = NULL;
        }
    }
    s_touch_ok = (s_touch_handle != NULL);
    if (!s_touch_ok) {
        ESP_LOGE(TAG, "触摸不可用：请检查 I2C 总线/复位引脚/供电");
    }

    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.disp = disp;
    indev_drv.read_cb = lvgl_touch_cb;
    s_pointer = lv_indev_drv_register(&indev_drv);
    if (!s_pointer) return ESP_ERR_NO_MEM;
    lv_timer_set_period(indev_drv.read_timer, 10);

    /* 5. 创建 2ms 高精度心跳定时器 */
    const esp_timer_create_args_t tick_args = {
        .callback = &lvgl_tick_timer_cb,
        .name = "lvgl_tick"
    };
    esp_timer_handle_t tick_timer = NULL;
    esp_timer_create(&tick_args, &tick_timer);
    esp_timer_start_periodic(tick_timer, 2000);

    if (ui_lock(portMAX_DELAY)) {
        s_screen_home = ui_view_home_create();
        s_screen_player = ui_view_player_create();
        s_screen_uac = ui_view_uac_create();
        s_screen_files = ui_view_files_create();
        s_screen_settings = ui_view_settings_create();
        s_screen_usb_mode = ui_view_usbmode_create();

        lv_scr_load(s_screen_home);
        s_last_activity_us = esp_timer_get_time();
        ui_unlock();
    }

    /* 7. 启动常驻渲染线程 (Core 0) */
    xTaskCreatePinnedToCore(lvgl_task, "lvgl_task", 10240, NULL, 4, NULL, 0);

    ESP_LOGI(TAG, "UI 系统初始化完成，全新主界面已点亮！");
    return ESP_OK;
}
