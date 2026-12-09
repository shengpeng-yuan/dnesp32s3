#ifndef __MOD_AUDIO_H__
#define __MOD_AUDIO_H__

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    MOD_AUDIO_IDLE = 0,
    MOD_AUDIO_PLAYING,
    MOD_AUDIO_PAUSED,
    MOD_AUDIO_RECORDING,
} mod_audio_state_t;

bool mod_audio_init(void);

/* 异步播放，path 为 FatFs 路径，例如 "0:/music/a.wav" */
bool mod_audio_play(const char *path);

/* 播放/暂停切换 */
void mod_audio_pause_resume(void);
void mod_audio_stop(void);

bool mod_audio_record_start(void);
void mod_audio_record_stop(void);

mod_audio_state_t mod_audio_state(void);
void mod_audio_set_volume(uint8_t vol);
uint8_t mod_audio_volume(void);

/* 按设置里的 audio_out 切换耳机/喇叭通道，立即生效 */
void mod_audio_apply_output_route(void);

uint32_t mod_audio_pos_sec(void);
uint32_t mod_audio_total_sec(void);
uint32_t mod_audio_record_sec(void);

/* 取走一次“播放结束”事件（读取后自动清零） */
bool mod_audio_take_eof(void);

const char *mod_audio_current_path(void);
const char *mod_audio_last_record_path(void);

#endif /* __MOD_AUDIO_H__ */
