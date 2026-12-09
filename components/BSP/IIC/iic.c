#include "iic.h"

typedef struct {
    uint8_t is_init;
} iic_handle_t;

iic_handle_t iic_handle;

bool iic_init()
{
    if (iic_handle.is_init){
        return true;
    }

    i2c_config_t _config;
    _config.mode = I2C_MODE_MASTER;
    _config.scl_pullup_en = GPIO_PULLUP_ENABLE;
    _config.sda_pullup_en = GPIO_PULLUP_ENABLE;
    _config.master.clk_speed = 400000;
    _config.scl_io_num = SCL_PIN;
    _config.sda_io_num = SDA_PIN;

    i2c_param_config(I2C_NUM_0, &_config);

    esp_err_t e = i2c_driver_install(I2C_NUM_0, _config.mode, 0, 0, 0);
    if (e != ESP_OK) {
        return false;
    }

    iic_handle.is_init = true;
    return true;
}