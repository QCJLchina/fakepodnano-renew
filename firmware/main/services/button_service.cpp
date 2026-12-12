/**
 * FAKE_POD_NANO 物理按键服务实现
 * ============================================
 * 轮询式按键扫描（10ms 采样 + 25ms 去抖），识别单击/双击/长按。
 * 每次电平变化都打印日志，方便确认按键实际接在哪个 GPIO。
 */

#include "button_service.h"
#include "board_config.h"
#include "player_service.h"
#include "ui_manager.h"
#include "usb_uac_service.h"
#include "ui_view_player.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_sleep.h"

static const char *TAG = "BTN";

#define BTN_FN_PIN    BTN_PIN
#define BTN_PWR_PIN   0

#define POLL_MS       10
#define DEBOUNCE_MS   25
#define LONG_PRESS_MS 1500
#define DOUBLE_GAP_MS 350

typedef struct {
    int pin;
    const char *name;
    int stable;          /* 去抖后的稳定电平 */
    int cand;            /* 候选电平 */
    int64_t cand_ms;     /* 候选开始时间(ms) */
    int64_t press_ms;    /* 按下时刻(ms) */
    int64_t last_release_ms;
    bool pending;
    bool wake_only;
} btn_ctx_t;

static void handle_release(btn_ctx_t *button, int64_t now)
{
    const int64_t duration = now - button->press_ms;
    const bool upper = button->pin == BTN_FN_PIN;
    if (button->wake_only || !ui_display_is_on() || duration < 30) return;
    if (!upper && duration >= 2500) {
        if (esp_sleep_enable_ext1_wakeup(1ULL << BTN_PWR_PIN, ESP_EXT1_WAKEUP_ANY_LOW) != ESP_OK) return;
        ui_display_off();
        esp_deep_sleep_start();
    }
    if (upper && duration >= LONG_PRESS_MS) {
        button->pending = false;
        if (usb_uac_service_start() == ESP_OK) ui_switch_view(UI_VIEW_UAC);
    } else if (button->pending) {
        button->pending = false;
        if (upper) player_next();
        else ui_display_off();
    } else {
        button->pending = true;
        button->last_release_ms = now;
    }
}

static void btn_task(void *arg)
{
    (void)arg;

    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << BTN_FN_PIN) | (1ULL << BTN_PWR_PIN);
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&io);

    btn_ctx_t fn = { .pin = BTN_FN_PIN, .name = "FN", .stable = 1, .cand = 1 };
    btn_ctx_t pw = { .pin = BTN_PWR_PIN, .name = "PWR", .stable = 1, .cand = 1 };
    btn_ctx_t *btns[2] = { &fn, &pw };

    ESP_LOGI(TAG, "按键扫描已启动 (FN=GPIO%d, PWR=GPIO%d)，按下任意键会打印日志", BTN_FN_PIN, BTN_PWR_PIN);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        int64_t now = esp_timer_get_time() / 1000;   /* ms */

        for (int i = 0; i < 2; i++) {
            btn_ctx_t *b = btns[i];
            int lvl = gpio_get_level((gpio_num_t)b->pin);

            if (lvl != b->cand) {
                b->cand = lvl;
                b->cand_ms = now;
            }
            if (b->pending && b->stable && now - b->last_release_ms >= DOUBLE_GAP_MS &&
                (lvl || b->cand_ms - b->last_release_ms >= DOUBLE_GAP_MS)) {
                if (!ui_lock(100)) continue;
                b->pending = false;
                if (ui_display_is_on()) {
                    const int step = b->pin == BTN_FN_PIN ? 5 : -5;
                    ESP_LOGI(TAG, "%s volume %+d", b->name, step);
                    ui_player_volume_step(step);
                }
                ui_unlock();
            }
            if (lvl == b->stable || now - b->cand_ms < DEBOUNCE_MS) continue;
            if (!ui_lock(100)) continue;
            b->stable = lvl;
            ESP_LOGI(TAG, "%s(GPIO%d) %s", b->name, b->pin, lvl ? "up" : "down");
            if (!lvl) {
                b->press_ms = b->cand_ms;
                b->wake_only = ui_display_wake();
                if (b->wake_only) fn.pending = pw.pending = false;
            } else {
                handle_release(b, b->cand_ms);
            }
            ui_unlock();
        }
    }
}

esp_err_t button_service_start(void)
{
    BaseType_t ret = xTaskCreatePinnedToCore(btn_task, "btn_task", 4096, NULL, 3, NULL, 0);
    return (ret == pdPASS) ? ESP_OK : ESP_FAIL;
}
