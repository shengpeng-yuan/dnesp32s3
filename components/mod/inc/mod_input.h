#ifndef __MOD_INPUT_H__
#define __MOD_INPUT_H__

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"

/* 逻辑按键定义（物理映射见 mod_input.c）：
 * KEY3 -> UP   KEY1 -> DOWN   KEY0 -> OK   KEY2 -> BACK   BOOT -> PLAY
 */
typedef enum
{
    MOD_KEY_UP = 0,
    MOD_KEY_DOWN,
    MOD_KEY_OK,
    MOD_KEY_BACK,
    MOD_KEY_PLAY,
    MOD_KEY_MAX,
} mod_key_t;

typedef enum
{
    MOD_KEY_EVT_SHORT = 0,      /* 短按 */
    MOD_KEY_EVT_LONG,           /* 长按 */
} mod_key_evt_type_t;

typedef struct
{
    mod_key_t          key;
    mod_key_evt_type_t type;
} mod_key_evt_t;

void mod_input_init(void);
bool mod_input_get(mod_key_evt_t *evt, TickType_t wait_ticks);
const char *mod_input_key_name(mod_key_t key);

#endif /* __MOD_INPUT_H__ */
