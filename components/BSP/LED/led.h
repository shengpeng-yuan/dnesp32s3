#include "driver/gpio.h"

#define led_gpio_pin    GPIO_NUM_1

typedef enum {
    LED_ON,
    LED_OFF,
}LED_STATUS;

#define led_on()  do {gpio_set_level(led_gpio_pin, 0);} while(0)
#define led_off() do {gpio_set_level(led_gpio_pin, 1);} while(0)


void led_init();

LED_STATUS led_status();