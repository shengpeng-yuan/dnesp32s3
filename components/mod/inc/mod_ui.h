#ifndef __MOD_UI_H__
#define __MOD_UI_H__

#include <stdbool.h>

typedef enum
{
    MOD_UI_RC_PLAY_PAUSE = 0,
    MOD_UI_RC_NEXT,
    MOD_UI_RC_PREV,
    MOD_UI_RC_VOL_UP,
    MOD_UI_RC_VOL_DOWN,
    MOD_UI_RC_REC_TOGGLE,
    MOD_UI_RC_PLAY_FILE,
    MOD_UI_RC_REFRESH,
} mod_ui_rc_t;

void mod_ui_init(void);

/* 供 WiFi / BLE 等远程通道调用的控制接口（线程安全，投递到 UI 任务处理） */
bool mod_ui_remote(mod_ui_rc_t cmd);

/* 按文件名播放 /music 目录下的曲目 */
bool mod_ui_remote_play(const char *file_name);

#endif /* __MOD_UI_H__ */
