set(src_dirs
    src)

set(inc_dirs
    inc)

set(requires
    driver
    fatfs
    esp_timer
    BSP
    LVGL)

idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS ${inc_dirs} REQUIRES ${requires})
