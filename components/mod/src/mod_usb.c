#include "mod_usb.h"
#include "mod_audio.h"
#include "mod_uac.h"

#include "spi_sdcard.h"
#include "sdmmc_cmd.h"

#include "tinyusb.h"
#include "tusb.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include <string.h>

#define USB_TAG         "mod_usb"
#define USB_SECTOR      512

static volatile bool s_active = false;
static bool s_installed = false;
static uint8_t s_tmp[USB_SECTOR] __attribute__((aligned(4)));

static bool usb_sd_ready(void)
{
    return s_active && card != NULL;
}

/* ---------------- TinyUSB MSC 回调 ---------------- */

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize)
{
    (void)lun;

    if (!usb_sd_ready())
    {
        return -1;
    }

    if (offset == 0 && (bufsize % USB_SECTOR) == 0)
    {
        size_t count = bufsize / USB_SECTOR;

        return (sdmmc_read_sectors(card, buffer, lba, count) == ESP_OK) ? (int32_t)bufsize : -1;
    }

    uint8_t *dst = (uint8_t *)buffer;
    uint32_t remain = bufsize;
    uint32_t addr = lba;
    uint32_t off = offset;

    while (remain > 0)
    {
        if (sdmmc_read_sectors(card, s_tmp, addr, 1) != ESP_OK)
        {
            return -1;
        }

        uint32_t n = USB_SECTOR - off;

        if (n > remain)
        {
            n = remain;
        }

        memcpy(dst, s_tmp + off, n);
        dst += n;
        remain -= n;
        addr++;
        off = 0;
    }

    return (int32_t)bufsize;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize)
{
    (void)lun;

    if (!usb_sd_ready())
    {
        return -1;
    }

    if (offset == 0 && (bufsize % USB_SECTOR) == 0)
    {
        size_t count = bufsize / USB_SECTOR;

        return (sdmmc_write_sectors(card, buffer, lba, count) == ESP_OK) ? (int32_t)bufsize : -1;
    }

    const uint8_t *src = buffer;
    uint32_t remain = bufsize;
    uint32_t addr = lba;
    uint32_t off = offset;

    while (remain > 0)
    {
        if (sdmmc_read_sectors(card, s_tmp, addr, 1) != ESP_OK)
        {
            return -1;
        }

        uint32_t n = USB_SECTOR - off;

        if (n > remain)
        {
            n = remain;
        }

        memcpy(s_tmp + off, src, n);

        if (sdmmc_write_sectors(card, s_tmp, addr, 1) != ESP_OK)
        {
            return -1;
        }

        src += n;
        remain -= n;
        addr++;
        off = 0;
    }

    return (int32_t)bufsize;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size)
{
    (void)lun;

    if (!usb_sd_ready())
    {
        *block_count = 0;
        *block_size = USB_SECTOR;
        return;
    }

    *block_count = card->csd.capacity;
    *block_size = USB_SECTOR;
}

bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    (void)lun;
    return usb_sd_ready();
}

bool tud_msc_is_writable_cb(uint8_t lun)
{
    (void)lun;
    return usb_sd_ready();
}

bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject)
{
    (void)lun;
    (void)power_condition;
    (void)start;
    (void)load_eject;
    return true;
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16], uint8_t product_rev[4])
{
    (void)lun;

    memcpy(vendor_id, "TraeLab ", 8);
    memcpy(product_id, "ESP32S3 Player ", 16);
    memcpy(product_rev, "1.0 ", 4);
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16], void *buffer, uint16_t bufsize)
{
    (void)lun;
    (void)scsi_cmd;
    (void)buffer;
    (void)bufsize;

    /* 不支持的 SCSI 命令直接 STALL */
    return -1;
}

/* ---------------- 对外接口 ---------------- */

void mod_usb_init(void)
{
    s_active = false;
    s_installed = false;
}

bool mod_usb_enter(void)
{
    if (mod_uac_active())
    {
        ESP_LOGW(USB_TAG, "usb sound card mode is active");
        return false;
    }

    if (card == NULL)
    {
        ESP_LOGE(USB_TAG, "no sd card");
        return false;
    }

    mod_audio_stop();
    vTaskDelay(pdMS_TO_TICKS(400));

    if (!s_installed)
    {
        tinyusb_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));

        esp_err_t err = tinyusb_driver_install(&cfg);

        if (err != ESP_OK)
        {
            ESP_LOGE(USB_TAG, "tinyusb install failed: %d", err);
            return false;
        }

        s_installed = true;
    }

    s_active = true;
    ESP_LOGI(USB_TAG, "usb msc mode on");

    return true;
}

void mod_usb_exit(void)
{
    if (!s_active && !s_installed)
    {
        return;
    }

    s_active = false;

    if (s_installed)
    {
        tinyusb_driver_uninstall();
        s_installed = false;
    }

    vTaskDelay(pdMS_TO_TICKS(300));

    /* 重新挂载 TF 卡，让电脑上的改动对固件可见 */
    sd_spi_init();

    ESP_LOGI(USB_TAG, "usb msc mode off");
}

bool mod_usb_active(void)
{
    return s_active;
}

bool mod_usb_mounted(void)
{
    return s_installed && tud_mounted();
}
