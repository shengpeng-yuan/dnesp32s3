#ifndef __MOD_USB_H__
#define __MOD_USB_H__

#include <stdbool.h>

void mod_usb_init(void);

/* 进入 U 盘模式：停止音频，把 TF 卡裸扇区暴露给电脑 */
bool mod_usb_enter(void);

/* 退出 U 盘模式：卸载 TinyUSB 并重新挂载 FATFS */
void mod_usb_exit(void);

bool mod_usb_active(void);
bool mod_usb_mounted(void);

#endif /* __MOD_USB_H__ */
