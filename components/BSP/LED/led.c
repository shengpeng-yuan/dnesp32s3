#include "led.h"


void led_init()
{
    gpio_config_t _config;
    _config.mode = GPIO_MODE_INPUT_OUTPUT;
    _config.pull_up_en = GPIO_PULLUP_DISABLE;
    _config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    _config.pin_bit_mask = (1ul << led_gpio_pin);
    _config.intr_type = GPIO_INTR_DISABLE;

    gpio_config(&_config);

    led_off();
}

LED_STATUS led_status()
{
    return gpio_get_level(led_gpio_pin) ? LED_OFF : LED_ON;
}