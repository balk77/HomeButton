idf_component_register(
    SRCS "display_spi.c"
    INCLUDE_DIRS "include"
    REQUIRES driver freertos esp_timer i2c_mcp23008
)
