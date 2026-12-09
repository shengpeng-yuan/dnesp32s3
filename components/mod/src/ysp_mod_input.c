#include <stdio.h>
#include "ysp_mod_input.h"

QueueHandle_t key_evt_queue = NULL;


void ysp_mod_input_init()
{
    key_init();
    key_evt_queue = xQueueCreate(20, sizeof(uint8_t));
}


void ysp_mod_input_proc()
{
    uint8_t key_id;
    while(1) {
        if (xQueueReceive(key_evt_queue, &key_id, portMAX_DELAY)) {
            switch(key_id) {
                case 0:
                    printf("boot key is press\n");
                    break;
                default:
                    printf("unknow key\n");
                    break;
            }
        }
    }
}