/**
 * FAKE_POD_NANO TF 卡曲库实现
 */

#include "sd_library.h"
#include "board_config.h"

#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include "music_order.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"

static const char *TAG = "SD_LIB";
static const char *MOUNT = "/sdcard";
static bool s_mounted = false;

esp_err_t sd_library_mount(void)
{
    if (s_mounted) return ESP_OK;

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = (gpio_num_t)SD_PIN_CLK;
    slot.cmd = (gpio_num_t)SD_PIN_CMD;
    slot.d0 = (gpio_num_t)SD_PIN_D0;
    slot.d1 = (gpio_num_t)SD_PIN_D1;
    slot.d2 = (gpio_num_t)SD_PIN_D2;
    slot.d3 = (gpio_num_t)SD_PIN_D3;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 16 * 1024,
    };

    sdmmc_card_t *card = NULL;
    esp_err_t ret = esp_vfs_fat_sdmmc_mount(MOUNT, &host, &slot, &mount_cfg, &card);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "TF 卡挂载失败: %s", esp_err_to_name(ret));
        return ret;
    }
    s_mounted = true;
    ESP_LOGI(TAG, "TF 卡已挂载到 %s（FAT16/FAT32/exFAT）", MOUNT);
    return ESP_OK;
}

esp_err_t sd_library_first_track(char *out_path, size_t out_len)
{
    if (!out_path || out_len < 16) return ESP_ERR_INVALID_ARG;
    if (!s_mounted) return ESP_ERR_INVALID_STATE;

    DIR *dir = opendir(MOUNT);
    if (!dir) return ESP_FAIL;

    esp_err_t ret = ESP_ERR_NOT_FOUND;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_type == DT_DIR || !music_playable(ent->d_name)) continue;
        size_t prefix = strlen(MOUNT) + 1;
        if (prefix + strlen(ent->d_name) >= out_len) continue;
        if (ret == ESP_OK && music_compare_names(ent->d_name, out_path + prefix) >= 0) continue;
        snprintf(out_path, out_len, "%s/%s", MOUNT, ent->d_name);
        ret = ESP_OK;
    }
    closedir(dir);
    if (ret == ESP_OK) ESP_LOGI(TAG, "选中曲目: %s", out_path);
    return ret;
}
