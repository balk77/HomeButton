#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OB_STS35_I2C_ADDR       0x4A
#define OB_STS35_EXT_I2C_ADDR   0x4B
#define OB_STS35_MAIN_OFFSET_C  (-1.5f)
#define OB_LTR303_I2C_ADDR      0x29
#define OB_BME280_I2C_ADDR_1    0x76
#define OB_BME280_I2C_ADDR_2    0x77
#define OB_STS35_POLL_MS        30000

typedef struct {
    bool has_temp;
    float temp_c;
    bool has_temp2;
    float temp2_c;
    bool has_lux;
    uint16_t lux;
    bool has_bme280;
    float pressure_hpa;
    float humidity_pct;
    bool has_chip_temp;
    float chip_temp_c;
} ob_sensors_snapshot_t;

typedef void (*ob_sts35_sample_cb_t)(float temp_c, void *ctx);

/**
 * @brief Initialize sensor I2C bus on explicit runtime SDA/SCL GPIOs and probe
 *        STS35 #1 (0x4A), STS35 #2 (0x4B), LTR-303/329 (0x29), BME280 (0x76/0x77),
 *        plus the ESP32-S3 internal temperature sensor.
 */
esp_err_t sts35_init_pins(int sda_gpio, int scl_gpio);

/**
 * @brief Initialize sensor I2C bus using Kconfig default pins (V1: GPIO1/2, V2: GPIO47/48).
 */
esp_err_t sts35_init(void);

/**
 * @brief Trigger a single-shot STS35 #1 (0x4A) measurement with -1.5 C offset and CRC-8 check.
 */
esp_err_t sts35_read_once(float *out_temp_c);

/**
 * @brief Return the most recently sampled primary temperature in degrees Celsius.
 */
bool sts35_get_last_temp(float *out_temp_c);

/**
 * @brief Copy the latest multi-sensor snapshot (thread-safe).
 */
void ob_sensors_get_snapshot(ob_sensors_snapshot_t *out);

/**
 * @brief Start the 30-second periodic multi-sensor sampling task on Core 0.
 */
esp_err_t sts35_start_polling(ob_sts35_sample_cb_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
