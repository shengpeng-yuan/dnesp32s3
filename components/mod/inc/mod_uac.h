#ifndef __MOD_UAC_H__
#define __MOD_UAC_H__

#include <stdbool.h>

/* 进入 USB 声卡模式：电脑把设备识别成 USB 扬声器，声音从板载喇叭输出 */
bool mod_uac_enter(void);

/* 退出 USB 声卡模式：卸载 TinyUSB，停止 I2S 输出 */
void mod_uac_exit(void);

/* 声卡模式是否已开启 */
bool mod_uac_active(void);

/* 电脑是否已经枚举并连接（USB 挂载） */
bool mod_uac_mounted(void);

/* 主机是否正在推流（UAC alt=1） */
bool mod_uac_streaming(void);

#endif /* __MOD_UAC_H__ */
