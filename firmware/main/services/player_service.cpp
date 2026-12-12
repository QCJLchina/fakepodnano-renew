/**
 * FAKE_POD_NANO 本地音频播放服务实现
 */

#include "player_service.h"
#include "audio_pipeline.h"
#include "decoder_base.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "music_order.h"
#include <dirent.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "PLAYER_SVC";

#define PCM_CHUNK_BYTES (1152 * 2 * sizeof(int16_t))

extern const uint8_t demo_start[] asm("_binary_NightLine_mp3_start");
extern const uint8_t demo_end[] asm("_binary_NightLine_mp3_end");

static FILE *open_track(const char *path)
{
    if (strcmp(path, PLAYER_DEMO_PATH) != 0) {
        FILE *file = fopen(path, "rb");
        if (file) setvbuf(file, nullptr, _IOFBF, 16384);
        return file;
    }
    return fmemopen(const_cast<uint8_t *>(demo_start), demo_end - demo_start, "rb");
}

static player_status_t s_status = {
    .state = PLAYER_STATE_STOPPED,
    .volume = 80,
};

static SemaphoreHandle_t s_mutex = NULL;
static play_mode_t s_play_mode = PLAY_MODE_REPEAT_ALL;
static TaskHandle_t s_task_handle = NULL;
static FILE *s_current_file = NULL;
static AudioDecoder *s_decoder = NULL;
static bool s_req_stop = false;
static bool s_req_new_track = false;
static bool s_req_seek = false;
static uint32_t s_seek_sec = 0;
static bool s_output_held = false;
static char s_next_path[PLAYER_PATH_SIZE] = {0};

static void player_release_output(void)
{
    if (s_output_held) {
        audio_pipeline_release(AUDIO_OWNER_PLAYER);
        s_output_held = false;
    }
}

static void player_output_error(esp_err_t error)
{
    ESP_LOGE(TAG, "Audio output failed: %s", esp_err_to_name(error));
    player_release_output();
    if (s_decoder) {
        s_decoder->close();
        delete s_decoder;
        s_decoder = NULL;
    }
    if (s_current_file) {
        fclose(s_current_file);
        s_current_file = NULL;
    }
    s_status.state = PLAYER_STATE_ERROR;
}

/* ---------------------------------------------------------------
 * 核心后台播放线程
 * --------------------------------------------------------------- */
static void player_task(void *arg)
{
    ESP_LOGI(TAG, "播放服务线程已启动");

    uint8_t *pcm_buf = static_cast<uint8_t *>(arg);

    while (1) {
        /* 1. 检查是否有新曲目播放请求 */
        if (s_req_new_track) {
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_req_new_track = false;

            /* 清理上一曲 */
            if (s_decoder) {
                s_decoder->close();
                delete s_decoder;
                s_decoder = NULL;
            }
            if (s_current_file) {
                fclose(s_current_file);
                s_current_file = NULL;
            }
            player_release_output();
            s_req_seek = false;

            /* 打开新文件 */
            s_current_file = open_track(s_next_path);
            if (s_current_file) {
                s_decoder = audio_decoder_create_for_file(s_next_path, s_current_file);
                if (s_decoder) {
                    snprintf(s_status.current_path, sizeof(s_status.current_path), "%s", s_next_path);
                    s_status.track_info = *s_decoder->get_info();
                    s_status.total_time_sec = s_status.track_info.total_time_sec;
                    s_status.current_time_sec = 0;
                    s_status.state = PLAYER_STATE_PLAYING;

                    if (audio_pipeline_acquire(AUDIO_OWNER_PLAYER) != ESP_OK) {
                        ESP_LOGW(TAG, "I2S 正被 USB 声卡占用，拒绝本地播放");
                        s_decoder->close();
                        delete s_decoder;
                        s_decoder = NULL;
                        fclose(s_current_file);
                        s_current_file = NULL;
                        s_status.state = PLAYER_STATE_ERROR;
                        xSemaphoreGive(s_mutex);
                        continue;
                    }
                    s_output_held = true;
                    const auto &track = s_status.track_info;
                    esp_err_t setup = track.is_dop_dsd ? audio_pipeline_reconfig_dop(&track.fmt)
                                                       : audio_pipeline_reconfig(&track.fmt);
                    if (setup != ESP_OK) {
                        player_output_error(setup);
                        xSemaphoreGive(s_mutex);
                        continue;
                    }
                    ESP_LOGI(TAG, "开始播放: %s (格式: %lu Hz, %d bit, %d 声道)",
                             s_status.current_path,
                             (unsigned long)s_status.track_info.fmt.sample_rate,
                             s_status.track_info.fmt.bits_per_sample,
                             s_status.track_info.fmt.channels);
                } else {
                    ESP_LOGE(TAG, "创建解码器失败: %s", s_next_path);
                    fclose(s_current_file);
                    s_current_file = NULL;
                    s_status.state = PLAYER_STATE_ERROR;
                }
            } else {
                ESP_LOGE(TAG, "无法打开音频文件: %s", s_next_path);
                s_status.state = PLAYER_STATE_ERROR;
            }
            xSemaphoreGive(s_mutex);
        }

        /* 2. 检查停止请求 */
        if (s_req_stop) {
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_req_stop = false;
            if (s_decoder) {
                s_decoder->close();
                delete s_decoder;
                s_decoder = NULL;
            }
            if (s_current_file) {
                fclose(s_current_file);
                s_current_file = NULL;
            }
            s_req_seek = false;
            s_status.state = PLAYER_STATE_STOPPED;
            player_release_output();
            audio_pipeline_flush();
            xSemaphoreGive(s_mutex);
        }

        /* 跳转只在本任务里做，避免和 decode_frame 同时操作同一个 FILE */
        if (s_req_seek && s_decoder && s_status.state == PLAYER_STATE_PLAYING) {
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            uint32_t sec = s_seek_sec;
            s_req_seek = false;
            xSemaphoreGive(s_mutex);
            if (s_decoder->seek(sec)) {
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                s_status.current_time_sec = sec;
                xSemaphoreGive(s_mutex);
            }
        }

        /* 3. 正常播放循环 */
        if (s_status.state == PLAYER_STATE_PLAYING && s_decoder) {
            size_t out_bytes = 0;
            bool ok = s_decoder->decode_frame(pcm_buf, PCM_CHUNK_BYTES, &out_bytes);

            if (ok && out_bytes > 0) {
                size_t written = 0;
                esp_err_t result = audio_pipeline_write(pcm_buf, out_bytes, &written, 200);
                if (result != ESP_OK) {
                    xSemaphoreTake(s_mutex, portMAX_DELAY);
                    player_output_error(result);
                    xSemaphoreGive(s_mutex);
                    continue;
                }

                const audio_track_info_t *info = s_decoder->get_info();
                if (info && s_mutex && xSemaphoreTake(s_mutex, 0) == pdTRUE) {
                    s_status.current_time_sec = info->current_time_sec;
                    xSemaphoreGive(s_mutex);
                }
            } else if (!ok) {
                /* 播放结束 */
                ESP_LOGI(TAG, "曲目播放完成: %s", s_status.current_path);
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                s_status.state = PLAYER_STATE_COMPLETED;
                const bool demo = strcmp(s_status.current_path, PLAYER_DEMO_PATH) == 0;
                if (demo) s_status.current_time_sec = s_status.total_time_sec;
                if (s_decoder) {
                    s_decoder->close();
                    delete s_decoder;
                    s_decoder = NULL;
                }
                if (s_current_file) {
                    fclose(s_current_file);
                    s_current_file = NULL;
                }
                player_release_output();
                xSemaphoreGive(s_mutex);

                if (demo) continue;
                if (s_play_mode == PLAY_MODE_REPEAT_ONE) {
                    player_play(s_status.current_path);
                } else {
                    player_next();
                }
                continue;
            }
        } else {
            /* 暂停或停止状态下休眠等待 */
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

/* ---------------------------------------------------------------
 * 公共控制 API
 * --------------------------------------------------------------- */
esp_err_t player_service_init(void)
{
    if (s_task_handle) return ESP_OK;

    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;

    void *buffer = heap_caps_malloc(PCM_CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buffer) buffer = malloc(PCM_CHUNK_BYTES);
    if (!buffer) {
        vSemaphoreDelete(s_mutex);
        s_mutex = NULL;
        return ESP_ERR_NO_MEM;
    }
    BaseType_t ret = xTaskCreatePinnedToCore(
        player_task, "player_task", 24576, buffer, 5, &s_task_handle, 1);
    if (ret != pdPASS) {
        free(buffer);
        vSemaphoreDelete(s_mutex);
        s_mutex = NULL;
    }

    return (ret == pdPASS) ? ESP_OK : ESP_FAIL;
}

esp_err_t player_play(const char *filepath)
{
    if (!filepath || !s_task_handle) return ESP_ERR_INVALID_ARG;
    if (strlen(filepath) >= sizeof(s_next_path)) return ESP_ERR_INVALID_SIZE;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    snprintf(s_next_path, sizeof(s_next_path), "%s", filepath);
    s_req_new_track = true;
    xSemaphoreGive(s_mutex);

    return ESP_OK;
}

/* ---------------------------------------------------------------
 * 上一首 / 下一首：扫描当前曲目所在目录内的可播放文件，循环切换
 * --------------------------------------------------------------- */
/* 单次扫描保留相邻曲目和循环边界。内存固定，文件名不再缩到 127 字节。 */
static esp_err_t play_sibling(int step)
{
    if (!s_task_handle) return ESP_ERR_INVALID_STATE;
    struct Search {
        char path[PLAYER_PATH_SIZE];
        char best[sizeof(dirent::d_name)];
        char wrap[sizeof(dirent::d_name)];
    };
    Search *s = (Search *)heap_caps_calloc(1, sizeof(Search), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) return ESP_ERR_NO_MEM;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(s->path, s_status.current_path, sizeof(s->path));
    xSemaphoreGive(s_mutex);
    char *slash = strrchr(s->path, '/');
    if (!slash || slash == s->path) {
        free(s);
        return ESP_ERR_INVALID_STATE;
    }
    *slash = '\0';
    const char *base = slash + 1;
    DIR *dp = opendir(s->path);
    if (!dp) {
        free(s);
        return ESP_FAIL;
    }

    const bool shuffle = s_play_mode == PLAY_MODE_SHUFFLE;
    unsigned alternatives = 0;
    size_t space = sizeof(s->path) - (base - s->path);
    while (dirent *entry = readdir(dp)) {
        const char *name = entry->d_name;
        if (entry->d_type == DT_DIR || !music_playable(name) || strlen(name) >= space) continue;
        int cmp = music_compare_names(name, base);
        if (shuffle) {
            // 蓄水池抽样：排除当前曲目，只有一首时允许重播。
            if (!cmp) strcpy(s->wrap, name);
            else if ((unsigned)rand() % ++alternatives == 0) strcpy(s->best, name);
        } else {
            if (!s->wrap[0] || step * music_compare_names(name, s->wrap) < 0) strcpy(s->wrap, name);
            if (step * cmp > 0 && (!s->best[0] || step * music_compare_names(name, s->best) < 0))
                strcpy(s->best, name);
        }
    }
    closedir(dp);
    const char *chosen = s->best[0] ? s->best : s->wrap;
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    if (*chosen) {
        *slash = '/';
        strcpy(slash + 1, chosen);
        ret = player_play(s->path);
    }
    free(s);
    return ret;
}

esp_err_t player_next(void)
{
    return play_sibling(+1);
}

esp_err_t player_prev(void)
{
    return play_sibling(-1);
}

esp_err_t player_pause(void)
{
    if (!s_task_handle) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_status.state == PLAYER_STATE_PLAYING) {
        s_status.state = PLAYER_STATE_PAUSED;
    }
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t player_resume(void)
{
    if (!s_task_handle) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_status.state == PLAYER_STATE_PAUSED) {
        s_status.state = PLAYER_STATE_PLAYING;
    }
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t player_stop(void)
{
    if (!s_task_handle) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_req_stop = true;
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t player_seek(uint32_t sec)
{
    if (!s_task_handle) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_seek_sec = sec;
    s_req_seek = true;
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

void player_set_play_mode(play_mode_t mode)
{
    s_play_mode = mode;
}

play_mode_t player_get_play_mode(void)
{
    return s_play_mode;
}

esp_err_t player_set_volume(uint8_t vol)
{
    if (vol > 100) vol = 100;
    return audio_pipeline_set_volume(vol);
}

void player_get_status(player_status_t *out_status)
{
    if (!out_status) return;
    if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out_status = s_status;
    if (s_mutex) xSemaphoreGive(s_mutex);
    out_status->volume = audio_pipeline_get_volume();
}
