#include "mod_photo.h"
#include "camera.h"
#include "lcd.h"

#include "esp_camera.h"
#include "esp_jpg_decode.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ff.h"

#include <string.h>
#include <stdio.h>

#define PHOTO_TAG       "mod_photo"
#define PHOTO_W         320
#define PHOTO_H         240

static bool s_cam_ready = false;
static uint16_t *s_frame = NULL;

static bool photo_cam_init(void)
{
    if (s_cam_ready)
    {
        return true;
    }

    CAM_PWDN(0);
    CAM_RST(0);
    vTaskDelay(pdMS_TO_TICKS(20));
    CAM_RST(1);
    vTaskDelay(pdMS_TO_TICKS(20));

    camera_config_t cfg = {
        .pin_pwdn = CAM_PIN_PWDN,
        .pin_reset = CAM_PIN_RESET,
        .pin_xclk = CAM_PIN_XCLK,
        .pin_sccb_sda = CAM_PIN_SIOD,
        .pin_sccb_scl = CAM_PIN_SIOC,
        .pin_d7 = CAM_PIN_D7,
        .pin_d6 = CAM_PIN_D6,
        .pin_d5 = CAM_PIN_D5,
        .pin_d4 = CAM_PIN_D4,
        .pin_d3 = CAM_PIN_D3,
        .pin_d2 = CAM_PIN_D2,
        .pin_d1 = CAM_PIN_D1,
        .pin_d0 = CAM_PIN_D0,
        .pin_vsync = CAM_PIN_VSYNC,
        .pin_href = CAM_PIN_HREF,
        .pin_pclk = CAM_PIN_PCLK,
        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_JPEG,
        .frame_size = FRAMESIZE_VGA,
        .jpeg_quality = 12,
        .fb_count = 2,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
    };

    if (esp_camera_init(&cfg) != ESP_OK)
    {
        ESP_LOGE(PHOTO_TAG, "camera init failed");
        return false;
    }

    s_cam_ready = true;
    return true;
}

bool mod_photo_capture(const char *path)
{
    ESP_LOGI(PHOTO_TAG, "capture -> %s", path);

    if (!photo_cam_init())
    {
        ESP_LOGE(PHOTO_TAG, "camera init failed");
        return false;
    }

    camera_fb_t *fb = esp_camera_fb_get();

    if (fb == NULL)
    {
        ESP_LOGE(PHOTO_TAG, "fb_get failed");
        return false;
    }

    ESP_LOGI(PHOTO_TAG, "fb %ux%u len=%u fmt=%d",
             (unsigned)fb->width, (unsigned)fb->height, (unsigned)fb->len, (int)fb->format);

    bool ok = false;
    FIL file;
    FRESULT res = f_open(&file, path, FA_CREATE_ALWAYS | FA_WRITE);

    if (res == FR_OK)
    {
        UINT bw = 0;

        res = f_write(&file, fb->buf, fb->len, &bw);

        if (res == FR_OK && bw == fb->len)
        {
            ok = true;
        }
        else
        {
            ESP_LOGE(PHOTO_TAG, "write %u/%u res=%d", (unsigned)bw, (unsigned)fb->len, (int)res);
        }

        f_close(&file);

        if (!ok)
        {
            f_unlink(path);
        }
    }
    else
    {
        ESP_LOGE(PHOTO_TAG, "open for write failed: %d", (int)res);
    }

    esp_camera_fb_return(fb);

    ESP_LOGI(PHOTO_TAG, "capture %s", ok ? "ok" : "failed");

    return ok;
}

typedef struct
{
    FIL     file;
    bool    valid;
    FSIZE_t pos;
    FSIZE_t size;
} jpg_ctx_t;

static size_t jpg_reader(void *arg, size_t index, uint8_t *buf, size_t len)
{
    jpg_ctx_t *ctx = (jpg_ctx_t *)arg;
    UINT br = 0;

    /* buf == NULL 表示"跳过这段数据"（跳过不处理的 JPEG 段），
     * 只需报告已跳过 len 字节；返回 0 会被上层判为读取失败。
     * 不更新 pos，下次真正读时会按 index 重新定位。 */
    if (buf == NULL)
    {
        return len;
    }

    if (!ctx->valid || len == 0)
    {
        return 0;
    }

    if ((FSIZE_t)index != ctx->pos)
    {
        if (f_lseek(&ctx->file, index) != FR_OK)
        {
            ESP_LOGE(PHOTO_TAG, "lseek %u failed (size=%u)",
                     (unsigned)index, (unsigned)ctx->size);
            return 0;
        }

        ctx->pos = (FSIZE_t)index;
    }

    FRESULT res = f_read(&ctx->file, buf, len, &br);

    if (res != FR_OK || br == 0)
    {
        ESP_LOGE(PHOTO_TAG, "read %u/%u res=%d got %u (size=%u,pos=%u)",
                 (unsigned)index, (unsigned)len, (int)res, (unsigned)br,
                 (unsigned)ctx->size, (unsigned)ctx->pos);
        return 0;
    }

    ctx->pos += br;

    return br;
}

static bool jpg_writer(void *arg, uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint8_t *data)
{
    (void)arg;

    /* esp_jpg_decode 会在解码开始/结束各回调一次，此时 data 为 NULL（只表示开始/结束），
     * 不能当成像素数据处理，否则会访问空指针直接崩溃 */
    if (data == NULL || s_frame == NULL)
    {
        return true;
    }

    if (x >= PHOTO_W || y >= PHOTO_H)
    {
        return true;
    }

    uint16_t copy_w = (x + w > PHOTO_W) ? (PHOTO_W - x) : w;
    uint16_t copy_h = (y + h > PHOTO_H) ? (PHOTO_H - y) : h;

    for (uint16_t row = 0; row < copy_h; row++)
    {
        /* tjpgd 输出的是 RGB888（每像素 3 字节），需要转成 LCD 的 RGB565；
         * 摄像头安装方向与屏幕相反，这里按行做上下翻转 */
        const uint8_t *src = data + (uint32_t)row * w * 3;
        uint16_t *dst = s_frame + (uint32_t)(PHOTO_H - 1 - (y + row)) * PHOTO_W + x;

        for (uint16_t col = 0; col < copy_w; col++)
        {
            uint16_t r = src[0];
            uint16_t g = src[1];
            uint16_t b = src[2];

            dst[col] = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
            src += 3;
        }
    }

    return true;
}

esp_err_t mod_photo_display_jpg(const char *path)
{
    if (s_frame == NULL)
    {
        s_frame = heap_caps_malloc(PHOTO_W * PHOTO_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);

        if (s_frame == NULL)
        {
            return ESP_ERR_NO_MEM;
        }
    }

    jpg_ctx_t ctx = { .valid = false };

    if (f_open(&ctx.file, path, FA_READ) != FR_OK)
    {
        return ESP_FAIL;
    }

    ctx.valid = true;
    ctx.pos = 0;
    ctx.size = f_size(&ctx.file);
    size_t size = (size_t)ctx.size;

    memset(s_frame, 0, PHOTO_W * PHOTO_H * sizeof(uint16_t));

    esp_err_t err = esp_jpg_decode(size, JPG_SCALE_2X, jpg_reader, jpg_writer, &ctx);
    f_close(&ctx.file);

    if (err != ESP_OK)
    {
        ESP_LOGE(PHOTO_TAG, "decode failed: %d (%s)", (int)err, path);
        return err;
    }

    lcd_color_fill(0, 0, PHOTO_W - 1, PHOTO_H - 1, s_frame);
    return ESP_OK;
}

void mod_photo_camera_release(void)
{
    if (s_cam_ready)
    {
        esp_camera_deinit();
        s_cam_ready = false;
    }
}
