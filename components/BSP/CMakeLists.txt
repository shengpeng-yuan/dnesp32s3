set(src_dirs 
    KEY
    LED
    XL9555
    IIC)

set(inc_dirs
    KEY
    LED
    XL9555
    IIC)

set(requires
    driver)

idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS ${inc_dirs} REQUIRES ${requires})

