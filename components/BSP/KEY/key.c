#include "key.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

extern QueueHandle_t key_evt_queue;

void key_boot_isr_handler(void* arg)
{
    // printf("boot key is press");
    uint8_t key_id = 0;
    xQueueSendFromISR(key_evt_queue, &key_id, NULL);
}

void key_init()
{
    gpio_config_t _config;
    _config.mode = GPIO_MODE_INPUT;
    _config.pull_up_en = GPIO_PULLUP_ENABLE;
    _config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    _config.pin_bit_mask = (1ul << key_boot_pin);
    _config.intr_type = GPIO_INTR_NEGEDGE;
    gpio_config(&_config);

    gpio_install_isr_service(0);
    gpio_isr_handler_add(key_boot_pin, key_boot_isr_handler, NULL);

}