#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "LED.h"
#include "KEY.h"

#include "ysp_mod_input.h"

volatile uint8_t key_flag = 0;

portMUX_TYPE mmux = portMUX_INITIALIZER_UNLOCKED;

// 注意：ESP-IDF 的 Xtensa 端口里 StackType_t 是 uint8_t（1 字节），
// 所以数组长度 = 栈字节数，且 xTaskCreateStatic 的栈大小参数单位是“字节”。
// 之前写成 [1024] 实际只有 1024 字节(1KB)，printf 一调用就栈溢出导致重启。
StackType_t key_task_stack[4096]; // 按键任务堆栈：4096 字节 = 4KB
StaticTask_t key_task_TCB;        // 按键任务控制块

StackType_t led_task_stack[2048]; // LED任务堆栈：2048 字节 = 2KB
StaticTask_t led_task_TCB;        // LED任务控制块

void key_task_func(void*)
{
    // uint8_t key_press_flag = 0;
    // while(1) {
    //     key_press_flag = key_scan();
    //     if (key_press_flag)
    //     {
    //         taskENTER_CRITICAL(&mmux);
    //         key_flag = 1;
    //         taskEXIT_CRITICAL(&mmux);
    //         key_press_flag = 0;
    //     }
    //     vTaskDelay(10);
    // }

    ysp_mod_input_proc();

    // while(1) {
    //     vTaskDelay(20);
    // }
}

void led_task_func(void*)
{
    while(1) {
        taskENTER_CRITICAL(&mmux);
        if (led_status() == LED_ON) {
            led_off();
        } else {
            led_on();
        }
        taskEXIT_CRITICAL(&mmux);
        vTaskDelay(500);
    }
}

void app_main(void)
{
    // LED_Init();
    led_init();
    ysp_mod_input_init();

    // 直接传 sizeof(数组)（=栈字节数），单位与 ESP-IDF 一致
    xTaskCreateStatic(key_task_func, "key_task", sizeof(key_task_stack), NULL, 3, key_task_stack, &key_task_TCB);
    xTaskCreateStatic(led_task_func, "led_task", sizeof(led_task_stack), NULL, 2, led_task_stack, &led_task_TCB);

    
}
