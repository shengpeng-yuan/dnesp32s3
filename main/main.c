#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_system.h"
#include "esp_log.h"

#include "iic.h"
#include "spi.h"
#include "key.h"
#include "led.h"
#include "xl9555.h"
#include "24cxx.h"
#include "ap3216c.h"
#include "qma6100p.h"
#include "es8388.h"
#include "i2s.h"
#include "lcd.h"
#include "exfuns.h"
#include "esp_rtc.h"

#include "mod_settings.h"
#include "mod_storage.h"
#include "mod_audio.h"
#include "mod_input.h"
#include "mod_sensor.h"
#include "mod_net.h"
#include "mod_ble.h"
#include "mod_usb.h"
#include "mod_ui.h"

i2c_obj_t i2c0_master;

void app_main(void)
{
    esp_err_t ret;

    ESP_LOGW("main", "boot: reset reason = %d", (int)esp_reset_reason());

    ret = nvs_flash_init();

    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }

    /* 板载基础外设 */
    led_init();
    key_init();
    i2c0_master = iic_init(I2C_NUM_0);
    spi2_init();
    xl9555_init(i2c0_master);
    at24cxx_init(i2c0_master);
    ap3216c_init(i2c0_master);
    qma6100p_init(i2c0_master);

    /* 音频：ES8388 + I2S */
    es8388_init(i2c0_master);
    es8388_adda_cfg(1, 0);
    es8388_input_cfg(0);
    es8388_output_cfg(1, 1);
    es8388_hpvol_set(20);
    es8388_spkvol_set(20);
    xl9555_pin_write(SPK_EN_IO, 0);
    i2s_init();

    /* 显示 */
    lcd_init();
    lcd_clear(WHITE);

    /* 系统时间：无电池 RTC，首次上电给个默认值，后续可由 SNR/WiFi 校准 */
    rtc_get_time();

    if (calendar.year < 2024)
    {
        rtc_set_time(2026, 1, 1, 12, 0, 0);
    }

    /* 参数与存储 */
    mod_settings_init();

    if (!mod_storage_init())
    {
        lcd_show_string(10, 10, 300, 16, 16, "SD card mount failed!", RED);
        vTaskDelay(1000);
    }

    /* 音频引擎、按键、传感器、网络 */
    mod_audio_init();
    mod_input_init();
    mod_sensor_init();
    mod_usb_init();
    mod_net_init();
    mod_ble_init();

    /* 界面最后启动，确保远程控制队列已就绪 */
    mod_ui_init();
}
