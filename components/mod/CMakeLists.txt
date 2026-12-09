set(src_dirs 
    src)

set(inc_dirs
    inc)

set(requires
    driver
    BSP)

idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS ${inc_dirs} REQUIRES ${requires})

