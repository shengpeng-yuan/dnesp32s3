#include "mod_sensor.h"
#include "mod_settings.h"
#include "mod_audio.h"

#include "qma6100p.h"
#include "xl9555.h"
#include "led.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"

#include <math.h>

#define SENSOR_TAG          "mod_sensor"
#define SENSOR_PERIOD_MS    100
#define SHAKE_DELTA_G       6.0f        /* 相对重力加速度的突变阈值 */
#define SHAKE_COOLDOWN_MS   1200

static mod_sensor_shake_cb_t s_shake_cb = NULL;
static int64_t s_last_shake_us = 0;

static void sensor_task(void *arg)
{
    qma6100p_rawdata_t data;
    int led_tick = 0;

    while (1)
    {
        qma6100p_read_rawdata(&data);

        int64_t now = esp_timer_get_time();

        if (mod_settings_get()->shake_next && data.acc_g > 0.1f &&
            fabsf(data.acc_g - 9.8f) > SHAKE_DELTA_G &&
            (now - s_last_shake_us) > (int64_t)SHAKE_COOLDOWN_MS * 1000)
        {
            s_last_shake_us = now;

            if (s_shake_cb != NULL)
            {
                s_shake_cb();
            }
        }

        /* 板载 LED 状态指示：录音常亮，播放慢闪，待机熄灭 */
        if (mod_audio_state() == MOD_AUDIO_RECORDING)
        {
            LED(1);
        }
        else if (mod_audio_state() == MOD_AUDIO_PLAYING)
        {
            if (++led_tick >= 5)
            {
                led_tick = 0;
                LED_TOGGLE();
            }
        }
        else
        {
            led_tick = 0;
            LED(0);
        }

        vTaskDelay(pdMS_TO_TICKS(SENSOR_PERIOD_MS));
    }
}

void mod_sensor_init(void)
{
    xTaskCreate(sensor_task, "mod_sensor", 4096, NULL, 2, NULL);
}

void mod_sensor_set_shake_cb(mod_sensor_shake_cb_t cb)
{
    s_shake_cb = cb;
}

void mod_sensor_beep(uint32_t ms)
{
    xl9555_pin_write(BEEP_IO, 0);
    vTaskDelay(pdMS_TO_TICKS(ms));
    xl9555_pin_write(BEEP_IO, 1);
}
