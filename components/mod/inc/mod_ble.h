#ifndef __MOD_BLE_H__
#define __MOD_BLE_H__

#include <stdbool.h>

void mod_ble_init(void);
bool mod_ble_connected(void);
const char *mod_ble_name(void);

#endif /* __MOD_BLE_H__ */
