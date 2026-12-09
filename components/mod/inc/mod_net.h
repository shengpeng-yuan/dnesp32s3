#ifndef __MOD_NET_H__
#define __MOD_NET_H__

#include <stdbool.h>

void mod_net_init(void);
bool mod_net_sta_connected(void);
const char *mod_net_ip(void);
const char *mod_net_ap_ssid(void);

#endif /* __MOD_NET_H__ */
