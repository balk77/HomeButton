idf_component_register(
    SRCS "i2c_mcp23008.c"
    INCLUDE_DIRS "include"
    REQUIRES driver freertos esp_timer
)
