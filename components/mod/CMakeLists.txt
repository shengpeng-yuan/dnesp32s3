set(src_dirs
    src)

set(inc_dirs
    inc)

set(requires
    driver
    fatfs
    esp_timer
    nvs_flash
    esp_wifi
    esp_event
    esp_netif
    esp_http_server
    bt
    lwip
    sdmmc
    BSP
    LVGL)

idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS ${inc_dirs} REQUIRES ${requires})
