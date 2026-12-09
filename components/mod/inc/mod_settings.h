#ifndef __MOD_SETTINGS_H__
#define __MOD_SETTINGS_H__

#include <stdbool.h>
#include <stdint.h>

/* 播放模式 */
typedef enum
{
    MOD_PLAY_MODE_LIST = 0,     /* 列表循环 */
    MOD_PLAY_MODE_SINGLE,       /* 单曲循环 */
    MOD_PLAY_MODE_SHUFFLE,      /* 随机播放 */
} mod_play_mode_t;

typedef struct
{
    uint32_t        magic;
    uint8_t         volume;         /* 0~30 */
    uint8_t         play_mode;      /* mod_play_mode_t */
    uint8_t         theme;          /* 0: 暗色 1: 亮色 */
    uint8_t         auto_theme;     /* 1: 根据环境光自动切换主题 */
    uint8_t         shake_next;     /* 1: 摇一摇切歌 */
    uint8_t         key_beep;       /* 1: 按键提示音 */
    uint8_t         reserved[2];
    uint16_t        crc;
} mod_settings_t;

void mod_settings_init(void);
mod_settings_t *mod_settings_get(void);
void mod_settings_save(void);
void mod_settings_reset(void);

const char *mod_settings_play_mode_name(uint8_t mode);

#endif /* __MOD_SETTINGS_H__ */
