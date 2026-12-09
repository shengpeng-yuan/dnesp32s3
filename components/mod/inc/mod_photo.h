#ifndef __MOD_PHOTO_H__
#define __MOD_PHOTO_H__

#include <stdbool.h>
#include "esp_err.h"

/* 拍一张照片并保存为 JPEG */
bool mod_photo_capture(const char *path);

/* 解码 JPEG 并直接绘制到 LCD（320x240） */
esp_err_t mod_photo_display_jpg(const char *path);

/* 释放摄像头，进入其它功能前调用 */
void mod_photo_camera_release(void);

#endif /* __MOD_PHOTO_H__ */
