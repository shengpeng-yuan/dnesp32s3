#include "mod_storage.h"
#include "mod_usb.h"
#include "spi_sdcard.h"
#include "exfuns.h"
#include "esp_rtc.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "ff.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define STORAGE_TAG     "mod_storage"

static bool s_mounted = false;

static bool storage_mkdir_if_need(const char *path)
{
    FF_DIR dir;
    FRESULT res = f_opendir(&dir, path);

    if (res == FR_OK)
    {
        f_closedir(&dir);
        return true;
    }

    res = f_mkdir(path);

    if (res == FR_OK)
    {
        ESP_LOGI(STORAGE_TAG, "create dir %s", path);
        return true;
    }

    ESP_LOGE(STORAGE_TAG, "create dir %s failed: %d", path, res);
    return false;
}

bool mod_storage_init(void)
{
    if (sd_spi_init() != ESP_OK)
    {
        s_mounted = false;
        ESP_LOGE(STORAGE_TAG, "sd card mount failed");
        return false;
    }

    s_mounted = true;
    exfuns_init();                       /* 为 FatFs 相关变量申请内存 */

    storage_mkdir_if_need(MOD_MUSIC_DIR);
    storage_mkdir_if_need(MOD_RECORD_DIR);
    storage_mkdir_if_need(MOD_PICTURE_DIR);
    storage_mkdir_if_need(MOD_PHOTO_DIR);

    return true;
}

bool mod_storage_is_mounted(void)
{
    return s_mounted;
}

static bool name_match_ext(const char *name, const char *const *exts)
{
    const char *dot = strrchr(name, '.');

    if (dot == NULL)
    {
        return false;
    }

    for (int i = 0; exts[i] != NULL; i++)
    {
        if (strcasecmp(dot, exts[i]) == 0)
        {
            return true;
        }
    }

    return false;
}

static int storage_scan_dir(const char *dir_path, const char *const *exts, mod_file_t *files, int max_num)
{
    FF_DIR dir;
    FILINFO info;
    FRESULT res;
    int count = 0;

    if (!s_mounted || files == NULL || max_num <= 0)
    {
        return 0;
    }

    if (mod_usb_active())
    {
        return 0;
    }

    res = f_opendir(&dir, dir_path);

    if (res != FR_OK)
    {
        return 0;
    }

    while (count < max_num)
    {
        res = f_readdir(&dir, &info);

        if (res != FR_OK || info.fname[0] == 0)
        {
            break;
        }

        if (info.fattrib & (AM_DIR | AM_HID | AM_SYS))
        {
            continue;
        }

        if (!name_match_ext(info.fname, exts))
        {
            continue;
        }

        memset(&files[count], 0, sizeof(mod_file_t));
        strncpy(files[count].name, info.fname, MOD_FILE_NAME_LEN - 1);

        if (strlen(dir_path) + 1 + strlen(info.fname) >= MOD_FILE_PATH_LEN)
        {
            continue;
        }

        strcpy(files[count].path, dir_path);
        strcat(files[count].path, "/");
        strcat(files[count].path, info.fname);
        files[count].size = info.fsize;
        count++;
    }

    f_closedir(&dir);

    return count;
}

static const char *const wav_mp3_exts[] = { ".wav", ".mp3", NULL };
static const char *const wav_exts[]      = { ".wav", NULL };
static const char *const pic_exts[]      = { ".jpg", ".jpeg", ".bmp", ".png", NULL };

int mod_storage_scan_music(mod_file_t *files, int max_num)
{
    return storage_scan_dir(MOD_MUSIC_DIR, wav_mp3_exts, files, max_num);
}

int mod_storage_scan_record(mod_file_t *files, int max_num)
{
    return storage_scan_dir(MOD_RECORD_DIR, wav_exts, files, max_num);
}

int mod_storage_scan_picture(mod_file_t *files, int max_num)
{
    return storage_scan_dir(MOD_PICTURE_DIR, pic_exts, files, max_num);
}

int mod_storage_scan_photo(mod_file_t *files, int max_num)
{
    return storage_scan_dir(MOD_PHOTO_DIR, pic_exts, files, max_num);
}

bool mod_storage_delete(const char *path)
{
    if (!s_mounted || path == NULL || mod_usb_active())
    {
        return false;
    }

    return f_unlink(path) == FR_OK;
}

bool mod_storage_exist(const char *path)
{
    FILINFO info;

    if (!s_mounted || path == NULL || mod_usb_active())
    {
        return false;
    }

    return f_stat(path, &info) == FR_OK;
}

bool mod_storage_mkdir(const char *path)
{
    if (!s_mounted || path == NULL)
    {
        return false;
    }

    return f_mkdir(path) == FR_OK;
}

void mod_storage_new_photo_path(char *path, uint32_t len)
{
    if (path == NULL || len == 0)
    {
        return;
    }

    rtc_get_time();

    snprintf(path, len, MOD_PHOTO_DIR "/IMG_%04d%02d%02d_%02d%02d%02d.jpg",
             calendar.year, calendar.month, calendar.date,
             calendar.hour, calendar.min, calendar.sec);

    if (mod_storage_exist(path))
    {
        char base[MOD_FILE_PATH_LEN];
        snprintf(base, sizeof(base), "%s", path);
        char *dot = strrchr(base, '.');

        if (dot != NULL)
        {
            *dot = '\0';
        }

        for (int i = 1; i < 100; i++)
        {
            snprintf(path, len, "%s_%02d.jpg", base, i);

            if (!mod_storage_exist(path))
            {
                break;
            }
        }
    }
}

void mod_storage_new_record_path(char *path, uint32_t len)
{
    if (path == NULL || len == 0)
    {
        return;
    }

    rtc_get_time();

    snprintf(path, len, MOD_RECORD_DIR "/REC_%04d%02d%02d_%02d%02d%02d.wav",
             calendar.year, calendar.month, calendar.date,
             calendar.hour, calendar.min, calendar.sec);

    /* 极端情况下（同一秒重复创建）追加序号 */
    if (mod_storage_exist(path))
    {
        char base[MOD_FILE_PATH_LEN];
        snprintf(base, sizeof(base), "%s", path);
        char *dot = strrchr(base, '.');

        if (dot != NULL)
        {
            *dot = '\0';
        }

        for (int i = 1; i < 100; i++)
        {
            snprintf(path, len, "%s_%02d.wav", base, i);

            if (!mod_storage_exist(path))
            {
                break;
            }
        }
    }
}
