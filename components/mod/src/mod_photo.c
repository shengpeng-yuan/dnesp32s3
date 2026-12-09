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
    if (!photo_cam_init())
    {
        return false;
    }

    camera_fb_t *fb = esp_camera_fb_get();

    if (fb == NULL)
    {
        return false;
    }

    bool ok = false;
    FIL file;

    if (f_open(&file, path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK)
    {
        UINT bw = 0;

        if (f_write(&file, fb->buf, fb->len, &bw) == FR_OK && bw == fb->len)
        {
            ok = true;
        }

        f_close(&file);

        if (!ok)
        {
            f_unlink(path);
        }
    }

    esp_camera_fb_return(fb);
    return ok;
}

typedef struct
{
    FIL  file;
    bool valid;
} jpg_ctx_t;

static size_t jpg_reader(void *arg, size_t index, uint8_t *buf, size_t len)
{
    jpg_ctx_t *ctx = (jpg_ctx_t *)arg;
    UINT br = 0;

    if (!ctx->valid || f_lseek(&ctx->file, index) != FR_OK)
    {
        return 0;
    }

    if (f_read(&ctx->file, buf, len, &br) != FR_OK)
    {
        return 0;
    }

    return br;
}

static bool jpg_writer(void *arg, uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint8_t *data)
{
    (void)arg;

    if (s_frame == NULL || x >= PHOTO_W || y >= PHOTO_H)
    {
        return true;
    }

    uint16_t copy_w = (x + w > PHOTO_W) ? (PHOTO_W - x) : w;
    uint16_t copy_h = (y + h > PHOTO_H) ? (PHOTO_H - y) : h;

    for (uint16_t row = 0; row < copy_h; row++)
    {
        uint8_t *dst = (uint8_t *)(s_frame + (y + row) * PHOTO_W + x);
        memcpy(dst, data + (uint32_t)row * w * 2, (size_t)copy_w * 2);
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
    size_t size = f_size(&ctx.file);

    memset(s_frame, 0, PHOTO_W * PHOTO_H * sizeof(uint16_t));

    esp_err_t err = esp_jpg_decode(size, JPG_SCALE_2X, jpg_reader, jpg_writer, &ctx);
    f_close(&ctx.file);

    if (err != ESP_OK)
    {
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
