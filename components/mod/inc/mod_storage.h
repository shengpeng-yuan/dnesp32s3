#ifndef __MOD_STORAGE_H__
#define __MOD_STORAGE_H__

#include <stdbool.h>
#include <stdint.h>

#define MOD_MUSIC_DIR       "0:/music"
#define MOD_RECORD_DIR      "0:/record"
#define MOD_PICTURE_DIR     "0:/picture"
#define MOD_PHOTO_DIR       "0:/photo"

#define MOD_FILE_NAME_LEN   64
#define MOD_FILE_PATH_LEN   96
#define MOD_FILE_MAX_NUM    16

typedef struct
{
    char     name[MOD_FILE_NAME_LEN];   /* 文件名 */
    char     path[MOD_FILE_PATH_LEN];   /* 完整路径，FatFs 格式 0:/xxx/yyy */
    uint32_t size;                      /* 文件大小 */
} mod_file_t;

bool mod_storage_init(void);
bool mod_storage_is_mounted(void);

int mod_storage_scan_music(mod_file_t *files, int max_num);
int mod_storage_scan_record(mod_file_t *files, int max_num);
int mod_storage_scan_picture(mod_file_t *files, int max_num);
int mod_storage_scan_photo(mod_file_t *files, int max_num);

bool mod_storage_delete(const char *path);
bool mod_storage_exist(const char *path);
bool mod_storage_mkdir(const char *path);

/* 生成录音文件名：0:/record/REC_YYYYMMDD_HHMMSS.wav，返回完整路径 */
void mod_storage_new_record_path(char *path, uint32_t len);

/* 生成照片文件名：0:/photo/IMG_YYYYMMDD_HHMMSS.jpg */
void mod_storage_new_photo_path(char *path, uint32_t len);

#endif /* __MOD_STORAGE_H__ */
