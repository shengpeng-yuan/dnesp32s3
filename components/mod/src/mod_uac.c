#include "mod_uac.h"
#include "mod_audio.h"
#include "mod_settings.h"

#include "es8388.h"
#include "i2s.h"
#include "xl9555.h"

#include "tinyusb.h"
#include "tusb.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include <string.h>

#define UAC_TAG             "mod_uac"

#define UAC_RATE            48000
#define UAC_CHANNELS        2
#define UAC_BYTES_PER_SAMP  2                                           /* 16bit */
#define UAC_PKT_BYTES       ((UAC_RATE / 1000) * UAC_CHANNELS * UAC_BYTES_PER_SAMP)
#define UAC_TASK_PRIO       7
#define UAC_TASK_STACK      4096
#define UAC_READ_MAX        (UAC_PKT_BYTES * 8)     /* 单次搬运上限，必须是 4 的倍数 */
#define UAC_BACKLOG_MAX     (UAC_PKT_BYTES * 20)    /* 允许积压约 20ms，超过就按整帧丢弃 */

#define UAC_ITF_AC          0
#define UAC_ITF_AS          1
#define UAC_EP_OUT          0x01

/* 配置描述符总长度（必须与实际数组一致，下面有静态断言保护） */
#define UAC_CFG_DESC_LEN (                      \
    TUD_CONFIG_DESC_LEN +                       \
    TUD_AUDIO10_DESC_STD_AC_LEN +               \
    TUD_AUDIO10_DESC_CS_AC_LEN(1) +             \
    TUD_AUDIO10_DESC_INPUT_TERM_LEN +           \
    TUD_AUDIO10_DESC_OUTPUT_TERM_LEN +          \
    TUD_AUDIO10_DESC_STD_AS_LEN +               \
    TUD_AUDIO10_DESC_STD_AS_LEN +               \
    TUD_AUDIO10_DESC_CS_AS_INT_LEN +            \
    TUD_AUDIO10_DESC_TYPE_I_FORMAT_LEN(1) +     \
    TUD_AUDIO10_DESC_STD_AS_ISO_EP_LEN +        \
    TUD_AUDIO10_DESC_CS_AS_ISO_EP_LEN)

static const tusb_desc_device_t s_dev_desc =
{
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = 0x00,
    .bDeviceSubClass    = 0x00,
    .bDeviceProtocol    = 0x00,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = 0x303A,           /* Espressif */
    .idProduct          = 0x80A0,
    .bcdDevice          = 0x0100,
    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,
    .bNumConfigurations = 0x01,
};

/* UAC1 扬声器：AC 接口(USB 流输入端子 -> 扬声器输出端子) + AS 接口(48k/16bit/2ch) */
static const uint8_t s_cfg_desc[] =
{
    TUD_CONFIG_DESCRIPTOR(1, 2, 0x00, UAC_CFG_DESC_LEN, 0x00, 100),

    /* --- 音频控制接口（无端点） --- */
    TUD_AUDIO10_DESC_STD_AC(UAC_ITF_AC, 0x00, 0x00),
    TUD_AUDIO10_DESC_CS_AC(0x0100,
                           TUD_AUDIO10_DESC_INPUT_TERM_LEN + TUD_AUDIO10_DESC_OUTPUT_TERM_LEN,
                           UAC_ITF_AS),
    TUD_AUDIO10_DESC_INPUT_TERM(0x01, AUDIO_TERM_TYPE_USB_STREAMING, 0x00, UAC_CHANNELS,
                                (uint16_t)(AUDIO10_CHANNEL_CONFIG_LEFT_FRONT | AUDIO10_CHANNEL_CONFIG_RIGHT_FRONT),
                                0x00, 0x00),
    TUD_AUDIO10_DESC_OUTPUT_TERM(0x02, AUDIO_TERM_TYPE_OUT_GENERIC_SPEAKER, 0x00, 0x01, 0x00),

    /* --- 音频流接口：alt0 零带宽，alt1 单端点输出 --- */
    TUD_AUDIO10_DESC_STD_AS_INT(UAC_ITF_AS, 0x00, 0x00, 0x00),
    TUD_AUDIO10_DESC_STD_AS_INT(UAC_ITF_AS, 0x01, 0x01, 0x00),
    TUD_AUDIO10_DESC_CS_AS_INT(0x01, 0x01, AUDIO10_DATA_FORMAT_TYPE_I_PCM),
    TUD_AUDIO10_DESC_TYPE_I_FORMAT(UAC_CHANNELS, UAC_BYTES_PER_SAMP, 8 * UAC_BYTES_PER_SAMP, UAC_RATE),
    TUD_AUDIO10_DESC_STD_AS_ISO_EP(UAC_EP_OUT,
                                   (uint8_t)(TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_ADAPTIVE),
                                   UAC_PKT_BYTES, 0x01, 0x00),
    TUD_AUDIO10_DESC_CS_AS_ISO_EP(0x00, AUDIO10_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_MILLISEC, 0x0001),
};

_Static_assert(sizeof(s_cfg_desc) == UAC_CFG_DESC_LEN, "UAC config descriptor length mismatch");

static const char *s_str_desc[] =
{
    (const char[]){ 0x09, 0x04 },       /* 0: 语言 ID（英文 0x0409） */
    "TraeLab",
    "ESP32S3 USB Speaker",
    "UAC0001",
};

static volatile bool s_active = false;
static volatile bool s_streaming = false;
static bool s_installed = false;
static TaskHandle_t s_task = NULL;
static uint8_t s_pcm[UAC_READ_MAX] __attribute__((aligned(4)));
static uint16_t s_pend_off = 0;                 /* s_pcm 中尚未写入 I2S 的起始偏移 */
static uint16_t s_pend_len = 0;                 /* s_pcm 中待写入 I2S 的总字节数 */

/* ---------------- TinyUSB 音频回调 ---------------- */

bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    (void)rhport;

    uint8_t alt = (uint8_t)(p_request->wValue & 0xFF);

    s_streaming = (alt != 0);
    s_pend_off = 0;
    s_pend_len = 0;

    if (s_streaming)
    {
        tud_audio_n_clear_ep_out_ff(0);
    }

    return true;
}

/* ---------------- 音频输出 ---------------- */

static void uac_i2s_start(void)
{
    uint8_t vol = mod_settings_get()->volume;

    if (vol > 30)
    {
        vol = 30;
    }

    i2s_trx_stop();
    es8388_adda_cfg(1, 0);
    es8388_hpvol_set(vol);
    es8388_spkvol_set(vol);
    es8388_sai_cfg(0, 3);
    mod_audio_apply_output_route();
    i2s_set_samplerate_bits_sample(UAC_RATE, I2S_BITS_PER_SAMPLE_16BIT);
    i2s_trx_start();
}

/* 非阻塞地往 I2S 写一包，返回实际写入字节数 */
static uint16_t uac_i2s_write(const uint8_t *buf, uint16_t len)
{
    size_t written = 0;

    if (i2s_write(I2S_NUM, buf, len, &written, 0) != ESP_OK)
    {
        return 0;
    }

    return (uint16_t)written;
}

static void uac_task(void *arg)
{
    (void)arg;

    while (s_active)
    {
        /* 1. 先把上次没写进 I2S 的残余数据补出去（不阻塞）。
         *    丢字节会让左右声道/采样点永久错位，表现为持续的刺耳噪声，
         *    所以必须保序续写。 */
        if (s_pend_off < s_pend_len)
        {
            uint16_t w = uac_i2s_write(s_pcm + s_pend_off, (uint16_t)(s_pend_len - s_pend_off));

            if (w > 0)
            {
                s_pend_off = (uint16_t)(s_pend_off + w);

                if (s_pend_off >= s_pend_len)
                {
                    s_pend_off = 0;
                    s_pend_len = 0;
                }
            }
            else
            {
                vTaskDelay(1);      /* I2S DMA 满了，让出 CPU */
            }

            continue;
        }

        if (!s_streaming)
        {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }

        uint16_t avail = tud_audio_n_available(0);

        if (avail < 4)
        {
            vTaskDelay(1);
            continue;
        }

        /* 2. FIFO 里出现非整帧字节数，说明上游已经丢过半包、流被错位了。
         *    整块清空并从头开始，避免出现“一起来就不消失”的刺耳噪声。 */
        if (avail & 0x03)
        {
            s_pend_off = 0;
            s_pend_len = 0;
            tud_audio_n_clear_ep_out_ff(0);
            continue;
        }

        /* 3. 背压：主机时钟与 I2S 时钟不可能完全一致，积压到上限就按整帧丢弃，
         *    既控制延迟，也避免 TinyUSB 的 FIFO 在中断里溢出。 */
        if (avail > UAC_BACKLOG_MAX)
        {
            uint16_t drop = (uint16_t)((avail - UAC_PKT_BYTES) & ~0x03U);

            while (drop > 0)
            {
                uint16_t n = (drop > sizeof(s_pcm)) ? (uint16_t)sizeof(s_pcm) : drop;

                n = (uint16_t)(n & ~0x03U);

                if (tud_audio_n_read(0, s_pcm, n) == 0)
                {
                    break;
                }

                drop = (uint16_t)(drop - n);
            }

            continue;
        }

        /* 4. 只搬运 4 字节整帧 */
        uint16_t want = (avail > UAC_READ_MAX) ? (uint16_t)UAC_READ_MAX : avail;

        want = (uint16_t)(want & ~0x03U);

        if (want == 0)
        {
            vTaskDelay(1);
            continue;
        }

        uint16_t n = tud_audio_n_read(0, s_pcm, want);

        if (n == 0)
        {
            vTaskDelay(1);
            continue;
        }

        uint16_t w = uac_i2s_write(s_pcm, n);

        if (w >= n)
        {
            s_pend_off = 0;
            s_pend_len = 0;
        }
        else
        {
            s_pend_off = w;
            s_pend_len = n;
        }
    }

    s_task = NULL;
    vTaskDelete(NULL);
}

/* ---------------- 对外接口 ---------------- */

bool mod_uac_enter(void)
{
    if (s_active)
    {
        return true;
    }

    mod_audio_stop();
    vTaskDelay(pdMS_TO_TICKS(300));

    uac_i2s_start();

    if (!s_installed)
    {
        tinyusb_config_t cfg;

        memset(&cfg, 0, sizeof(cfg));
        cfg.device_descriptor = &s_dev_desc;
        cfg.configuration_descriptor = s_cfg_desc;
        cfg.string_descriptor = s_str_desc;
        cfg.string_descriptor_count = (int)(sizeof(s_str_desc) / sizeof(s_str_desc[0]));

        esp_err_t err = tinyusb_driver_install(&cfg);

        if (err != ESP_OK)
        {
            ESP_LOGE(UAC_TAG, "tinyusb install failed: %d", err);
            i2s_trx_stop();
            return false;
        }

        s_installed = true;
    }

    s_streaming = false;
    s_pend_off = 0;
    s_pend_len = 0;
    s_active = true;
    xTaskCreate(uac_task, "mod_uac", UAC_TASK_STACK, NULL, UAC_TASK_PRIO, &s_task);

    ESP_LOGI(UAC_TAG, "usb sound card on (%d Hz)", UAC_RATE);

    return true;
}

void mod_uac_exit(void)
{
    if (!s_active && !s_installed)
    {
        return;
    }

    s_active = false;
    s_streaming = false;

    /* 等输出任务自行退出，之后再拆 TinyUSB */
    for (int i = 0; i < 50 && s_task != NULL; i++)
    {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (s_installed)
    {
        tinyusb_driver_uninstall();
        s_installed = false;
    }

    i2s_trx_stop();

    ESP_LOGI(UAC_TAG, "usb sound card off");
}

bool mod_uac_active(void)
{
    return s_active;
}

bool mod_uac_mounted(void)
{
    return s_installed && tud_mounted();
}

bool mod_uac_streaming(void)
{
    return s_streaming;
}
