/**
 * FAKE_POD_NANO TF 卡曲库
 * 挂载 SDMMC 4-bit，并在根目录挑出第一首可播放文件。
 */

#pragma once

#include "esp_err.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 挂载 /sdcard。卡不在或格式不对时返回错误，不阻断其余启动。 */
esp_err_t sd_library_mount(void);

/**
 * 按音乐库的名称顺序在根目录选取第一首支持的音频。
 * @param out_path 建议使用 PLAYER_PATH_SIZE，成功时写入 "/sdcard/文件名"。
 */
esp_err_t sd_library_first_track(char *out_path, size_t out_len);

#ifdef __cplusplus
}
#endif
