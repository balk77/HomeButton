idf_component_register(
    SRCS "serial_provision.c"
    INCLUDE_DIRS "include"
    REQUIRES driver freertos json nvs_flash display_spi
)
