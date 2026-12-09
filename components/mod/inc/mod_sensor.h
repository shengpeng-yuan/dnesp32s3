#ifndef __MOD_SENSOR_H__
#define __MOD_SENSOR_H__

#include <stdbool.h>
#include <stdint.h>

typedef void (*mod_sensor_shake_cb_t)(void);

void mod_sensor_init(void);
void mod_sensor_set_shake_cb(mod_sensor_shake_cb_t cb);
void mod_sensor_beep(uint32_t ms);

#endif /* __MOD_SENSOR_H__ */
