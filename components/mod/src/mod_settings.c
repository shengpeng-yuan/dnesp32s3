#include "mod_settings.h"
#include "24cxx.h"
#include "esp_log.h"
#include <stddef.h>
#include <string.h>

#define SETTINGS_TAG        "mod_settings"
#define SETTINGS_MAGIC      0x4D504C31U     /* "MPL1" */
#define SETTINGS_EE_ADDR    0x00

static mod_settings_t s_settings;

static uint16_t settings_crc16(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0xFFFF;

    for (uint32_t i = 0; i < len; i++)
    {
        crc ^= data[i];

        for (int b = 0; b < 8; b++)
        {
            crc = (crc & 0x0001) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
        }
    }

    return crc;
}

static void settings_defaults(void)
{
    memset(&s_settings, 0, sizeof(s_settings));
    s_settings.magic      = SETTINGS_MAGIC;
    s_settings.volume     = 20;
    s_settings.play_mode  = MOD_PLAY_MODE_LIST;
    s_settings.theme      = 0;
    s_settings.auto_theme = 0;
    s_settings.shake_next = 1;
    s_settings.key_beep   = 1;
    s_settings.audio_out  = MOD_AUDIO_OUT_BOTH;
}

void mod_settings_init(void)
{
    mod_settings_t tmp;

    at24cxx_read(SETTINGS_EE_ADDR, (uint8_t *)&tmp, sizeof(tmp));

    if (tmp.magic != SETTINGS_MAGIC ||
        tmp.crc != settings_crc16((const uint8_t *)&tmp, offsetof(mod_settings_t, crc)) ||
        tmp.volume > 30 || tmp.play_mode > MOD_PLAY_MODE_SHUFFLE ||
        tmp.audio_out > MOD_AUDIO_OUT_BOTH)
    {
        ESP_LOGW(SETTINGS_TAG, "no valid settings in eeprom, load defaults");
        settings_defaults();
        mod_settings_save();
    }
    else
    {
        memcpy(&s_settings, &tmp, sizeof(s_settings));
    }
}

mod_settings_t *mod_settings_get(void)
{
    return &s_settings;
}

void mod_settings_save(void)
{
    s_settings.magic = SETTINGS_MAGIC;
    s_settings.crc = settings_crc16((const uint8_t *)&s_settings, offsetof(mod_settings_t, crc));
    at24cxx_write(SETTINGS_EE_ADDR, (uint8_t *)&s_settings, sizeof(s_settings));
}

void mod_settings_reset(void)
{
    settings_defaults();
    mod_settings_save();
}

const char *mod_settings_play_mode_name(uint8_t mode)
{
    switch (mode)
    {
        case MOD_PLAY_MODE_LIST:    return "List Loop";
        case MOD_PLAY_MODE_SINGLE:  return "Single Loop";
        case MOD_PLAY_MODE_SHUFFLE: return "Shuffle";
        default:                    return "Unknown";
    }
}

const char *mod_settings_audio_out_name(uint8_t out)
{
    switch (out)
    {
        case MOD_AUDIO_OUT_SPEAKER:   return "Speaker";
        case MOD_AUDIO_OUT_HEADPHONE: return "Headphone";
        case MOD_AUDIO_OUT_BOTH:      return "Both";
        default:                      return "Unknown";
    }
}
