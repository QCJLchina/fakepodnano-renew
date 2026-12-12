/**
 * FAKE_POD_NANO 音频输出管线实现 (I2S DMA + CS43131)
 */

#include "audio_pipeline.h"
#include "board.h"
#include "board_config.h"
#include "dac_cs43131.h"

#include <string.h>
#include <math.h>
#include <stdlib.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"

static const char *TAG = "AUDIO_PIPE";

static i2s_chan_handle_t s_tx_chan = NULL;
static SemaphoreHandle_t s_lock = NULL;
static audio_owner_t s_owner = AUDIO_OWNER_NONE;
static audio_format_t s_current_fmt = {
    .sample_rate = 48000,
    .bits_per_sample = 32,      /* 必须与 AUDIO_OUTPUT_SLOT_BITS 一致：链路固定 32bit 槽 */
    .channels = 2,
};
struct OutputControls {
    uint8_t volume = 80;
    bool muted = false;
};
static OutputControls s_player_controls;
static OutputControls s_usb_controls;
static bool s_controls_pending = true;

static OutputControls &active_controls()
{
    return s_owner == AUDIO_OWNER_UAC ? s_usb_controls : s_player_controls;
}

#define OUT_RATE_FIXED     48000
#define OUT_CHANNELS_FIXED 2

/* 输出链路固定 32bit 槽：任何源格式都转成 int32 左对齐立体声。
 * 槽宽的唯一来源是 AUDIO_OUTPUT_SLOT_BITS（见 dac_cs43131.h），
 * CS43131 的 ASP 常量与这里必须一致，改动只应发生在那一处。 */
#define OUT_BITS_FIXED     AUDIO_OUTPUT_SLOT_BITS

/* 编译期守住「重采样输出宽度」与「I2S 槽宽」的一致性 */
_Static_assert(OUT_BITS_FIXED == 32,
               "I2S 槽宽与 CS43131 ASP 常量（0x04/0x07/0x0F/LCPR=0x3F）绑定为 32bit");

static uint32_t s_dac_rate = 0;         /* DAC 当前已配置的采样率，0 = 尚未启动播放链路 */

static bool s_dop = false;
static constexpr unsigned DMA_FRAMES = 256;
static constexpr unsigned DMA_COUNT = 8;

// DMA 空闲时也要保持左右声道的 DoP 标记同步，否则暂停会让 DAC 失锁。
// 每个描述符都是偶数帧，DSF 每次写入也按偶数帧对齐。
static bool IRAM_ATTR fill_dop_idle(i2s_chan_handle_t, i2s_event_data_t *event, void *)
{
    auto *buf = static_cast<uint32_t *>(event->dma_buf);
    for (size_t i = 0; i < event->size / sizeof(uint32_t); i += 4) {
        buf[i] = buf[i + 1] = 0x05696900;
        buf[i + 2] = buf[i + 3] = 0xFA696900;
    }
    return false;
}

static audio_format_t s_src_fmt = {
    .sample_rate = OUT_RATE_FIXED,
    .bits_per_sample = 16,
    .channels = OUT_CHANNELS_FIXED,
};
static uint32_t s_conv_rate = OUT_RATE_FIXED;  /* 需要重采样时的目标采样率 */
static bool   s_conv_enabled = false;
static double s_src_pos = 0.0;          /* 重采样相位（可跨块为负） */
static int32_t s_prev[2] = { 0, 0 };    /* 上一块最后一帧，用于跨块插值 */
static int32_t *s_conv_buf = NULL;      /* 重采样输出缓冲（int32 左对齐）：复用，避免每块 malloc 打碎内部堆 */
static size_t   s_conv_cap = 0;         /* 当前容量（样本数，含双声道） */

/* 前置声明：均衡器系数重算（reconfig 中调用，定义在文件后部） */
static void eq_recompute(void);
typedef enum {
    PIPE_IDLE = 0,
    PIPE_HELD,
    PIPE_QUIESCE,
    PIPE_APPLY,
} pipe_phase_t;

static pipe_phase_t s_phase = PIPE_IDLE;
static int s_writers = 0;
static portMUX_TYPE s_phase_mux = portMUX_INITIALIZER_UNLOCKED;

static void phase_set(pipe_phase_t phase)
{
    portENTER_CRITICAL(&s_phase_mux);
    s_phase = phase;
    portEXIT_CRITICAL(&s_phase_mux);
}

static bool pipeline_lock(void)
{
    if (!s_lock) return false;
    return xSemaphoreTake(s_lock, pdMS_TO_TICKS(500)) == pdTRUE;
}

static void pipeline_unlock(void)
{
    if (s_lock) xSemaphoreGive(s_lock);
}

/* I2S 槽配置：固定 32bit Philips/立体声，不可按格式切换。
 * 与 CS43131 侧 ASP（32bit 槽）严格配对，见 dac_cs43131.h 的 AUDIO_OUTPUT_SLOT_BITS。 */
static i2s_std_slot_config_t make_slot_fixed_32bit(void)
{
    i2s_std_slot_config_t slot = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_32BIT,
        I2S_SLOT_MODE_STEREO
    );
    slot.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    return slot;
}

/* ---------------------------------------------------------------
 * 初始化 I2S 硬件通道
 * --------------------------------------------------------------- */
static esp_err_t i2s_driver_setup(const audio_format_t *fmt)
{
    /* 1. 通道分配（TX 主机） */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = DMA_COUNT;
    chan_cfg.dma_frame_num = DMA_FRAMES;
    chan_cfg.auto_clear_before_cb = true;

    esp_err_t ret = i2s_new_channel(&chan_cfg, &s_tx_chan, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "创建 I2S TX 通道失败: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 2. 标准 Philips 模式配置 */
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(fmt->sample_rate),
        .slot_cfg = make_slot_fixed_32bit(),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)AUDIO_I2S_BCK_IO,
            .ws   = (gpio_num_t)AUDIO_I2S_WS_IO,
            .dout = (gpio_num_t)AUDIO_I2S_DO_IO,
            .din  = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };

    ret = i2s_channel_init_std_mode(s_tx_chan, &std_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S 标准模式初始化失败: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = i2s_channel_enable(s_tx_chan);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "启动 I2S 通道失败: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "I2S 通道已就绪 (BCK=%d, WS=%d, DOUT=%d, %lu Hz, %d bit)",
             AUDIO_I2S_BCK_IO, AUDIO_I2S_WS_IO, AUDIO_I2S_DO_IO,
             (unsigned long)fmt->sample_rate, fmt->bits_per_sample);
    return ESP_OK;
}

/* ---------------------------------------------------------------
 * 音频管线初始化
 * --------------------------------------------------------------- */
esp_err_t audio_pipeline_init(void)
{
    ESP_LOGI(TAG, "初始化音频管线...");

    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (!s_lock) return ESP_ERR_NO_MEM;
    }

    i2c_master_bus_handle_t i2c_bus = board_i2c_bus_get();
    if (!i2c_bus) {
        ESP_LOGE(TAG, "无法获取 I2C 总线，必须先调用 board_init()");
        return ESP_ERR_INVALID_STATE;
    }

    /* 1. CS43131 只做控制口验证（复位 + 探测 + DevId 校验），不开耳放：
     *    耳放/晶振/ASP 由首次播放时的 audio_pipeline_reconfig() 触发，
     *    避免开机就给耳机放大器上电（待机功耗与常驻底噪）。 */
    esp_err_t ret = cs43131_init(i2c_bus);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "CS43131 控制口初始化失败: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 2. 初始化 ESP32 I2S DMA 主机通道 */
    ret = i2s_driver_setup(&s_current_fmt);
    if (ret != ESP_OK) {
        return ret;
    }

    ESP_LOGI(TAG, "音频管线初始化成功 (CS43131 + I2S DMA 就绪)！");
    return ESP_OK;
}

/* ---------------------------------------------------------------
 * 动态调整采样率与位深
 * --------------------------------------------------------------- */
esp_err_t audio_pipeline_acquire(audio_owner_t who)
{
    if (who == AUDIO_OWNER_NONE) return ESP_ERR_INVALID_ARG;
    if (!pipeline_lock()) return ESP_ERR_TIMEOUT;
    esp_err_t ret = ESP_OK;
    if (s_phase != PIPE_IDLE) {
        ret = ESP_ERR_INVALID_STATE;
    } else {
        s_owner = who;
        s_controls_pending = true;
        phase_set(PIPE_HELD);
    }
    pipeline_unlock();
    return ret;
}

void audio_pipeline_release(audio_owner_t who)
{
    if (!pipeline_lock()) return;
    if (s_owner == who && (s_phase == PIPE_HELD || s_phase == PIPE_QUIESCE)) {
        s_owner = AUDIO_OWNER_NONE;
        phase_set(PIPE_IDLE);
    }
    pipeline_unlock();
}

audio_owner_t audio_pipeline_owner(void)
{
    return s_owner;
}

static esp_err_t set_output_clock(const audio_format_t &hw, bool dop)
{
    if (s_current_fmt.sample_rate) {
        esp_err_t ret = i2s_channel_disable(s_tx_chan);
        if (ret != ESP_OK) return ret;
        s_current_fmt.sample_rate = 0;
    }

    // Avoid 45.1584 MHz: IDF 5.5.5's 32-bit fractional search overflows and
    // selects 3 + 26/223. Keep MCLK below 80 MHz and BCLK at 64 * Fs.
    i2s_std_clk_config_t clock = I2S_STD_CLK_DEFAULT_CONFIG(hw.sample_rate);
    if (hw.sample_rate == 176400 || hw.sample_rate == 384000) {
        clock.mclk_multiple = I2S_MCLK_MULTIPLE_128;
    } else if (hw.sample_rate == 352800) {
        clock.mclk_multiple = I2S_MCLK_MULTIPLE_192;
    }
    esp_err_t ret = i2s_channel_reconfig_std_clock(s_tx_chan, &clock);
    if (ret != ESP_OK) return ret;
    i2s_chan_info_t info = {};
    ret = i2s_channel_get_info(s_tx_chan, &info);
    if (ret != ESP_OK) return ret;
    const uint32_t target = hw.sample_rate * clock.mclk_multiple;
    const uint32_t delta = info.mclk_hz > target ? info.mclk_hz - target : target - info.mclk_hz;
    if (delta > target / 10000) {
        ESP_LOGE(TAG, "I2S MCLK error >100 ppm: %lu vs %lu Hz", (unsigned long)info.mclk_hz,
                 (unsigned long)target);
        return ESP_ERR_NOT_SUPPORTED;
    }
    ESP_LOGI(TAG, "I2S MCLK=%lu Hz / %d", (unsigned long)info.mclk_hz, clock.mclk_multiple);

    i2s_event_callbacks_t callbacks = {};
    if (dop) callbacks.on_sent = fill_dop_idle;
    ret = i2s_channel_register_event_callback(s_tx_chan, &callbacks, nullptr);
    if (ret != ESP_OK) return ret;
    ret = i2s_channel_enable(s_tx_chan);
    if (ret != ESP_OK) return ret;
    s_current_fmt = hw;
    // Clear stale DoP markers or fill every DMA buffer before enabling the DAC.
    if (dop || s_dop) {
        const unsigned drain_ms = (DMA_COUNT * DMA_FRAMES * 1000) / hw.sample_rate + 2;
        vTaskDelay(pdMS_TO_TICKS(drain_ms) + 1);
    }
    return ESP_OK;
}

static esp_err_t reconfig(const audio_format_t *fmt, bool dop)
{
    if (!fmt || !s_tx_chan) return ESP_ERR_INVALID_ARG;
    if (!pipeline_lock()) return ESP_ERR_TIMEOUT;
    if (s_owner == AUDIO_OWNER_NONE) {
        pipeline_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    const audio_format_t src = *fmt;
    if (dop && (s_owner != AUDIO_OWNER_PLAYER || src.channels != 2 || src.bits_per_sample != 24 ||
                (src.sample_rate != 176400 && src.sample_rate != 352800))) {
        pipeline_unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!src.sample_rate || (src.channels != 1 && src.channels != 2) ||
        (src.bits_per_sample != 16 && src.bits_per_sample != 24 && src.bits_per_sample != 32)) {
        pipeline_unlock();
        return ESP_ERR_INVALID_ARG;
    }
    audio_format_t hw = src;
    hw.channels = OUT_CHANNELS_FIXED;
    hw.bits_per_sample = OUT_BITS_FIXED;
    if (!cs43131_rate_supported(src.sample_rate)) hw.sample_rate = OUT_RATE_FIXED;
    const bool need_conv = src.bits_per_sample == 16 || src.channels == 1 ||
                           src.sample_rate != hw.sample_rate;

    phase_set(PIPE_QUIESCE);

    int spins = 0;
    int writers = 1;
    while (writers > 0 && spins < 300) {
        portENTER_CRITICAL(&s_phase_mux);
        writers = s_writers;
        portEXIT_CRITICAL(&s_phase_mux);
        if (writers > 0) {
            vTaskDelay(1);
            spins++;
        }
    }
    if (writers > 0) {
        phase_set(PIPE_HELD);
        pipeline_unlock();
        return ESP_ERR_TIMEOUT;
    }
    phase_set(PIPE_APPLY);
    esp_err_t ret = ESP_OK;
    const bool changed = s_dac_rate != hw.sample_rate || s_dop != dop || (dop && s_controls_pending);
    if (changed || s_controls_pending) {
        auto bus = board_i2c_bus_get();
        ret = bus ? cs43131_set_mute(bus, true) : ESP_ERR_INVALID_STATE;
        s_dac_rate = 0;
        if (ret == ESP_OK && changed) {
            ret = set_output_clock(hw, dop);
            if (ret == ESP_OK) ret = cs43131_start_playback(bus, hw.sample_rate, dop);
            if (ret == ESP_OK) s_dop = dop;
        }
        if (ret == ESP_OK) ret = cs43131_set_volume(bus, active_controls().volume);
        if (ret == ESP_OK) ret = cs43131_set_mute(bus, active_controls().muted);
        if (ret == ESP_OK) {
            s_dac_rate = hw.sample_rate;
            s_controls_pending = false;
        }
    }
    if (ret == ESP_OK) {
        s_src_fmt = src;
        s_conv_enabled = need_conv;
        s_conv_rate = hw.sample_rate;
        s_src_pos = 0;
        s_prev[0] = s_prev[1] = 0;
        eq_recompute();
        ESP_LOGI(TAG, "%s %lu Hz/%u bit/%u ch -> I2S %lu Hz/32 bit", dop ? "DoP" : "PCM",
                 (unsigned long)src.sample_rate, src.bits_per_sample, src.channels,
                 (unsigned long)hw.sample_rate);
    } else {
        ESP_LOGE(TAG, "I2S/DAC setup failed: %s", esp_err_to_name(ret));
    }
    phase_set(PIPE_HELD);
    pipeline_unlock();
    return ret;
}

esp_err_t audio_pipeline_reconfig(const audio_format_t *fmt)
{
    return reconfig(fmt, false);
}

esp_err_t audio_pipeline_reconfig_dop(const audio_format_t *fmt)
{
    return reconfig(fmt, true);
}

/* ---------------------------------------------------------------
 * 3 段 peaking 均衡器（自带 DSP，作用于 PCM 数据）
 * --------------------------------------------------------------- */
typedef struct {
    float b0, b1, b2, a1, a2;
    float z1[2], z2[2];   /* 两个声道状态 */
} eq_band_t;

static eq_band_t s_eq[3];
static int s_eq_preset = 0;          /* 0=关闭 */
static uint8_t *s_eq_buf = NULL;
static size_t s_eq_cap = 0;

/* 预设增益(dB)：低频120Hz / 中频1kHz / 高频8kHz */
static const float kEqGain[5][3] = {
    { 0.0f,  0.0f,  0.0f },   /* 关闭 */
    { 3.0f,  0.0f,  2.5f },   /* 流行 */
    { 4.5f, -1.0f,  3.5f },   /* 摇滚 */
    { 1.0f,  1.0f,  1.0f },   /* 古典 */
    {-2.0f,  4.0f, -1.0f },   /* 人声 */
};

static void eq_set_band(eq_band_t *b, float f0, float gain_db, float q, uint32_t fs)
{
    float A = powf(10.0f, gain_db / 40.0f);
    float w0 = 2.0f * (float)M_PI * f0 / (float)fs;
    float alpha = sinf(w0) / (2.0f * q);
    float cosw = cosf(w0);
    float a0 = 1.0f + alpha / A;
    b->b0 = (1.0f + alpha * A) / a0;
    b->b1 = (-2.0f * cosw) / a0;
    b->b2 = (1.0f - alpha * A) / a0;
    b->a1 = (-2.0f * cosw) / a0;
    b->a2 = (1.0f - alpha / A) / a0;
    b->z1[0] = b->z1[1] = 0.0f;
    b->z2[0] = b->z2[1] = 0.0f;
}

static void eq_recompute(void)
{
    uint32_t fs = s_current_fmt.sample_rate ? s_current_fmt.sample_rate : 48000;
    int p = (s_eq_preset < 0) ? 0 : (s_eq_preset > 4 ? 4 : s_eq_preset);
    const float *g = kEqGain[p];
    eq_set_band(&s_eq[0], 120.0f,  g[0], 1.0f, fs);
    eq_set_band(&s_eq[1], 1000.0f, g[1], 1.0f, fs);
    eq_set_band(&s_eq[2], 8000.0f, g[2], 1.0f, fs);
}

esp_err_t audio_pipeline_set_eq(int preset)
{
    if (preset < 0) preset = 0;
    if (preset > 4) preset = 4;
    s_eq_preset = preset;
    eq_recompute();
    ESP_LOGI(TAG, "均衡器预设 -> %d (0关/1流行/2摇滚/3古典/4人声)", preset);
    return ESP_OK;
}

int audio_pipeline_get_eq(void)
{
    return s_eq_preset;
}

/* 对一块 PCM 做 EQ（原地处理到 scratch 缓冲） */
static const void *eq_process(const void *data, size_t size_bytes, size_t *out_len)
{
    *out_len = size_bytes;
    if (s_eq_preset == 0 || size_bytes == 0) return data;
    /* DoP(DSD over PCM) 流必须原样透传，任何 DSP 都会破坏 0x05/0xFA 标记 */
    if (s_dop) return data;

    int bps = (s_current_fmt.bits_per_sample == 16) ? 2 : 4;
    size_t frames = size_bytes / (size_t)bps;

    if (size_bytes > s_eq_cap) {
        uint8_t *nb = (uint8_t *)realloc(s_eq_buf, size_bytes);
        if (!nb) return data;
        s_eq_buf = nb;
        s_eq_cap = size_bytes;
    }
    memcpy(s_eq_buf, data, size_bytes);

    int ch = (s_current_fmt.channels == 1) ? 1 : 2;
    for (size_t i = 0; i < frames; i++) {
        int c = (int)(i % (size_t)ch);
        float x;
        if (bps == 2) {
            x = (float)((int16_t *)s_eq_buf)[i] / 32768.0f;
        } else {
            x = (float)((int32_t *)s_eq_buf)[i] / 2147483648.0f;
        }
        for (int b = 0; b < 3; b++) {
            eq_band_t *e = &s_eq[b];
            float y = e->b0 * x + e->z1[c];
            e->z1[c] = e->b1 * x - e->a1 * y + e->z2[c];
            e->z2[c] = e->b2 * x - e->a2 * y;
            x = y;
        }
        if (x > 1.0f) x = 1.0f;
        if (x < -1.0f) x = -1.0f;
        if (bps == 2) {
            ((int16_t *)s_eq_buf)[i] = (int16_t)(x * 32767.0f);
        } else {
            ((int32_t *)s_eq_buf)[i] = (int32_t)(x * 2147483647.0f);
        }
    }
    return s_eq_buf;
}

/* ---------------------------------------------------------------
 * 转为立体声 int32 左对齐，仅在目标采样率不同时插值。
 * 源样本统一取到 int32 满量程域（16bit 左移 16），输出也是 int32。
 * --------------------------------------------------------------- */
static inline int32_t src_sample_at(const void *base, int32_t idx, int ch, const audio_format_t *f)
{
    if (idx < 0) return s_prev[ch < 0 ? 0 : (ch > 1 ? 1 : ch)];
    int c = (f->channels == 1) ? 0 : (ch > 1 ? 1 : ch);
    if (f->bits_per_sample == 16) {
        const int16_t *p = (const int16_t *)base;
        return (int32_t)p[(size_t)idx * f->channels + c] * 65536;
    }
    /* 24bit / 32bit 样本在内存里都是"左对齐 32 位"（解码器已 <<8 / 原样） */
    const int32_t *p = (const int32_t *)base;
    return p[(size_t)idx * f->channels + c];
}

/* 返回写入 out 的 int32 样本个数（立体声交错，左对齐） */
static size_t conv_to_fixed(const void *data, size_t in_bytes, int32_t *out, size_t out_cap_samples)
{
    const audio_format_t *f = &s_src_fmt;
    size_t bytes_per_sample = (f->bits_per_sample == 16) ? 2 : 4;
    size_t bpf = bytes_per_sample * f->channels;
    if (!bpf) return 0;
    uint32_t n = (uint32_t)(in_bytes / bpf);
    if (n == 0) return 0;

    if (f->sample_rate == s_conv_rate) {
        for (size_t frame = 0; frame < n; ++frame) {
            out[2 * frame] = src_sample_at(data, frame, 0, f);
            out[2 * frame + 1] = f->channels == 1 ? out[2 * frame] : src_sample_at(data, frame, 1, f);
        }
        return 2 * n;
    }
    double ratio = (double)f->sample_rate / (double)s_conv_rate;
    size_t o = 0;
    while (o + 2 <= out_cap_samples) {
        int32_t i0 = (int32_t)floor(s_src_pos);
        if (i0 + 1 >= (int32_t)n) break;
        double frac = s_src_pos - (double)i0;
        for (int ch = 0; ch < OUT_CHANNELS_FIXED; ch++) {
            int32_t s0 = src_sample_at(data, i0, ch, f);
            int32_t s1 = src_sample_at(data, i0 + 1, ch, f);
            double v = (double)s0 + ((double)s1 - (double)s0) * frac;
            if (v > 2147483647.0) v = 2147483647.0;
            else if (v < -2147483648.0) v = -2147483648.0;
            out[o + (size_t)ch] = (int32_t)v;
        }
        o += OUT_CHANNELS_FIXED;
        s_src_pos += ratio;
    }
    /* 跨块保留相位与最后一帧 */
    s_src_pos -= (double)n;
    if (n > 0) {
        s_prev[0] = src_sample_at(data, (int32_t)n - 1, 0, f);
        s_prev[1] = src_sample_at(data, (int32_t)n - 1, 1, f);
    }
    return o;
}

/* ---------------------------------------------------------------
 * PCM 数据流写入
 * --------------------------------------------------------------- */
esp_err_t audio_pipeline_write(const void *data, size_t size_bytes, size_t *bytes_written, uint32_t timeout_ms)
{
    if (bytes_written) *bytes_written = 0;
    if (!s_tx_chan || !data) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_phase_mux);
    if (s_phase != PIPE_HELD || s_controls_pending || !s_dac_rate || s_writers) {
        portEXIT_CRITICAL(&s_phase_mux);
        return ESP_ERR_INVALID_STATE;
    }
    s_writers++;
    portEXIT_CRITICAL(&s_phase_mux);

    const void *out = data;
    size_t out_len = size_bytes;

    if (s_conv_enabled) {
        size_t bpf = (((s_src_fmt.bits_per_sample == 16) ? 2 : 4) * s_src_fmt.channels);
        size_t in_frames = bpf ? (size_bytes / bpf) : 0;
        size_t out_frames = in_frames;
        if (s_src_fmt.sample_rate != s_conv_rate) {
            out_frames = ((uint64_t)(in_frames + 1) * s_conv_rate) / s_src_fmt.sample_rate + 2;
        }
        size_t need = out_frames * OUT_CHANNELS_FIXED;

        if (need > s_conv_cap) {
            int32_t *nb = (int32_t *)realloc(s_conv_buf, need * sizeof(int32_t));
            if (!nb) {
                /* 绝不能退回"按原始位宽直通"：链路已声明 32bit 槽，
                 * 送 16bit 数据只会变成满音量噪声。直接报错让播放层停播。 */
                portENTER_CRITICAL(&s_phase_mux);
                s_writers--;
                portEXIT_CRITICAL(&s_phase_mux);
                ESP_LOGE(TAG, "重采样缓冲扩容失败(%u 样本)，停止写入", (unsigned)need);
                return ESP_ERR_NO_MEM;
            }
            s_conv_buf = nb;
            s_conv_cap = need;
        }

        size_t got = conv_to_fixed(data, size_bytes, s_conv_buf, need);
        out = s_conv_buf;
        out_len = got * sizeof(int32_t);
    }

    if (out_len == 0) {
        portENTER_CRITICAL(&s_phase_mux);
        s_writers--;
        portEXIT_CRITICAL(&s_phase_mux);
        if (bytes_written) *bytes_written = size_bytes;
        return ESP_OK;
    }

    size_t eq_len = out_len;
    const void *eq_out = eq_process(out, out_len, &eq_len);

    size_t sent = 0;
    esp_err_t ret = i2s_channel_write(s_tx_chan, eq_out, eq_len, &sent, timeout_ms);
    if (ret == ESP_OK && sent != eq_len) ret = ESP_ERR_TIMEOUT;
    if (bytes_written) *bytes_written = ret == ESP_OK ? size_bytes : 0;

    portENTER_CRITICAL(&s_phase_mux);
    s_writers--;
    portEXIT_CRITICAL(&s_phase_mux);
    return ret;
}

esp_err_t audio_pipeline_flush(void)
{
    if (!s_tx_chan) return ESP_ERR_INVALID_STATE;
    /* auto_clear 会在停止写入后输出静音；这里不再二次 disable，避免和正在进行的 write 交叉。 */
    return ESP_OK;
}

/* ---------------------------------------------------------------
 * 音量控制
 * --------------------------------------------------------------- */
static esp_err_t update_volume(uint8_t volume, bool usb)
{
    if (!pipeline_lock()) return ESP_ERR_TIMEOUT;
    if (volume > 100) volume = 100;
    auto &controls = usb ? s_usb_controls : active_controls();
    const bool apply = s_owner != AUDIO_OWNER_NONE && &controls == &active_controls() &&
                       !s_controls_pending && s_dac_rate;
    esp_err_t result = apply ? cs43131_set_volume(board_i2c_bus_get(), volume) : ESP_OK;
    if (result == ESP_OK) controls.volume = volume;
    pipeline_unlock();
    return result;
}

esp_err_t audio_pipeline_set_volume(uint8_t volume)
{
    return update_volume(volume, false);
}

esp_err_t audio_pipeline_set_usb_volume(uint8_t volume)
{
    return update_volume(volume, true);
}

uint8_t audio_pipeline_get_volume(void)
{
    if (!pipeline_lock()) return 0;
    uint8_t volume = active_controls().volume;
    pipeline_unlock();
    return volume;
}

static esp_err_t update_mute(bool mute, bool usb)
{
    if (!pipeline_lock()) return ESP_ERR_TIMEOUT;
    auto &controls = usb ? s_usb_controls : active_controls();
    const bool apply = s_owner != AUDIO_OWNER_NONE && &controls == &active_controls() &&
                       !s_controls_pending && s_dac_rate;
    esp_err_t result = apply ? cs43131_set_mute(board_i2c_bus_get(), mute) : ESP_OK;
    if (result == ESP_OK) controls.muted = mute;
    pipeline_unlock();
    return result;
}

esp_err_t audio_pipeline_set_mute(bool mute)
{
    return update_mute(mute, false);
}

esp_err_t audio_pipeline_set_usb_mute(bool mute)
{
    return update_mute(mute, true);
}
