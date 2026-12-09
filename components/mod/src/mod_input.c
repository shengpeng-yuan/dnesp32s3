#include "mod_input.h"
#include "xl9555.h"
#include "key.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "esp_log.h"

#define INPUT_TAG           "mod_input"
#define INPUT_SCAN_MS       10          /* 扫描周期 */
#define INPUT_LONG_MS       700         /* 长按判定时间 */
#define INPUT_QUEUE_LEN     16

static QueueHandle_t s_evt_queue = NULL;

/* 每个物理按键的当前状态 */
typedef struct
{
    bool     pressed;
    bool     long_sent;
    int64_t  press_time_us;
} key_state_t;

static void input_emit(mod_key_t key, mod_key_evt_type_t type)
{
    mod_key_evt_t evt = { .key = key, .type = type };

    if (s_evt_queue != NULL)
    {
        /* 队列满时丢弃，避免阻塞按键扫描 */
        (void)xQueueSend(s_evt_queue, &evt, 0);
    }
}

static void input_task(void *arg)
{
    key_state_t ks[MOD_KEY_MAX] = {0};
    bool now[MOD_KEY_MAX];
    bool any_key = false;

    while (1)
    {
        /* 板载按键布局：
         * KEY3 -> UP      KEY1 -> DOWN     KEY0 -> OK
         * KEY2 -> BACK    BOOT -> PLAY
         * 全部低电平有效
         */
        now[MOD_KEY_UP]   = (xl9555_pin_read(KEY3_IO) == 0);
        now[MOD_KEY_DOWN] = (xl9555_pin_read(KEY1_IO) == 0);
        now[MOD_KEY_OK]   = (xl9555_pin_read(KEY0_IO) == 0);
        now[MOD_KEY_BACK] = (xl9555_pin_read(KEY2_IO) == 0);
        now[MOD_KEY_PLAY] = (gpio_get_level(BOOT_GPIO_PIN) == 0);

        for (int i = 0; i < MOD_KEY_MAX; i++)
        {
            if (now[i] && !ks[i].pressed)
            {
                ks[i].pressed = true;
                ks[i].long_sent = false;
                ks[i].press_time_us = esp_timer_get_time();
            }
            else if (now[i] && ks[i].pressed)
            {
                if (!ks[i].long_sent &&
                    (esp_timer_get_time() - ks[i].press_time_us) >= (int64_t)INPUT_LONG_MS * 1000)
                {
                    ks[i].long_sent = true;
                    input_emit((mod_key_t)i, MOD_KEY_EVT_LONG);
                }
            }
            else if (!now[i] && ks[i].pressed)
            {
                ks[i].pressed = false;

                if (!ks[i].long_sent)
                {
                    input_emit((mod_key_t)i, MOD_KEY_EVT_SHORT);
                }
            }

            any_key = any_key || now[i];
        }

        /* 没有任何按键时顺便清理 XL9555 的中断标志，避免总线中断常拉低影响其它外设 */
        (void)any_key;
        vTaskDelay(pdMS_TO_TICKS(INPUT_SCAN_MS));
    }
}

void mod_input_init(void)
{
    s_evt_queue = xQueueCreate(INPUT_QUEUE_LEN, sizeof(mod_key_evt_t));

    if (s_evt_queue == NULL)
    {
        ESP_LOGE(INPUT_TAG, "create event queue failed");
        return;
    }

    xTaskCreate(input_task, "mod_input", 3072, NULL, 4, NULL);
}

bool mod_input_get(mod_key_evt_t *evt, TickType_t wait_ticks)
{
    if (s_evt_queue == NULL || evt == NULL)
    {
        return false;
    }

    return xQueueReceive(s_evt_queue, evt, wait_ticks) == pdTRUE;
}

const char *mod_input_key_name(mod_key_t key)
{
    switch (key)
    {
        case MOD_KEY_UP:   return "UP";
        case MOD_KEY_DOWN: return "DOWN";
        case MOD_KEY_OK:   return "OK";
        case MOD_KEY_BACK: return "BACK";
        case MOD_KEY_PLAY: return "PLAY";
        default:           return "?";
    }
}
