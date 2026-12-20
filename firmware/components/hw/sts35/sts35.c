#include "sts35.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "driver/i2c_master.h"
#include "driver/temperature_sensor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sts35";

typedef struct {
    uint16_t dig_T1;
    int16_t dig_T2;
    int16_t dig_T3;
    uint16_t dig_P1;
    int16_t dig_P2;
    int16_t dig_P3;
    int16_t dig_P4;
    int16_t dig_P5;
    int16_t dig_P6;
    int16_t dig_P7;
    int16_t dig_P8;
    int16_t dig_P9;
    uint8_t dig_H1;
    int16_t dig_H2;
    uint8_t dig_H3;
    int16_t dig_H4;
    int16_t dig_H5;
    int8_t dig_H6;
} bme280_calib_t;

static i2c_master_bus_handle_t s_sts_bus = NULL;
static i2c_master_dev_handle_t s_sts_dev = NULL;
static i2c_master_dev_handle_t s_sts2_dev = NULL;
static i2c_master_dev_handle_t s_ltr_dev = NULL;
static i2c_master_dev_handle_t s_bme_dev = NULL;
static bme280_calib_t s_bme_calib;
static temperature_sensor_handle_t s_tsens = NULL;

static portMUX_TYPE s_snap_mux = portMUX_INITIALIZER_UNLOCKED;
static ob_sensors_snapshot_t s_snapshot = {0};

static ob_sts35_sample_cb_t s_cb = NULL;
static void *s_cb_ctx = NULL;

static uint8_t sensirion_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

static esp_err_t i2c_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(dev, buf, sizeof(buf), 50);
}

static esp_err_t i2c_read_regs(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *out, size_t len)
{
    return i2c_master_transmit_receive(dev, &reg, 1, out, len, 50);
}

static esp_err_t read_sts35_dev(i2c_master_dev_handle_t dev, float offset_c, float *out_temp_c)
{
    if (dev == NULL || out_temp_c == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Single-shot measurement, high repeatability, clock stretching disabled */
    const uint8_t cmd[2] = {0x24, 0x00};
    esp_err_t err = i2c_master_transmit(dev, cmd, sizeof(cmd), 30);
    if (err != ESP_OK) {
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(15));

    uint8_t rx[3] = {0};
    err = i2c_master_receive(dev, rx, sizeof(rx), 30);
    if (err != ESP_OK) {
        return err;
    }

    if (sensirion_crc8(rx, 2) != rx[2]) {
        ESP_LOGW(TAG, "STS35 CRC mismatch (rx=0x%02X%02X crc=0x%02X)", rx[0], rx[1], rx[2]);
        return ESP_ERR_INVALID_CRC;
    }

    uint16_t raw = (uint16_t)(((uint16_t)rx[0] << 8) | rx[1]);
    *out_temp_c = -45.0f + 175.0f * ((float)raw / 65535.0f) + offset_c;
    return ESP_OK;
}

static void init_ltr303_if_present(void)
{
    if (s_sts_bus == NULL || i2c_master_probe(s_sts_bus, OB_LTR303_I2C_ADDR, 30) != ESP_OK) {
        return;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OB_LTR303_I2C_ADDR,
        .scl_speed_hz = 400000,
    };
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(s_sts_bus, &dev_cfg, &dev) != ESP_OK) {
        return;
    }

    uint8_t part_id = 0, manu_id = 0;
    if (i2c_read_regs(dev, 0x86, &part_id, 1) != ESP_OK ||
        i2c_read_regs(dev, 0x87, &manu_id, 1) != ESP_OK ||
        part_id != 0xA0 || manu_id != 0x05) {
        ESP_LOGW(TAG, "I2C 0x29 unexpected LTR IDs (part=0x%02X manu=0x%02X)", part_id, manu_id);
        i2c_master_bus_rm_device(dev);
        return;
    }

    /* Soft reset, then 200 ms integration / 200 ms repeat, Gain 96x + Active mode */
    (void)i2c_write_reg(dev, 0x80, 0x02);
    vTaskDelay(pdMS_TO_TICKS(20));
    if (i2c_write_reg(dev, 0x85, 0x12) != ESP_OK ||
        i2c_write_reg(dev, 0x80, 0x1D) != ESP_OK) {
        i2c_master_bus_rm_device(dev);
        return;
    }

    s_ltr_dev = dev;
    ESP_LOGI(TAG, "Detected LTR-303/329 ambient light sensor at 0x%02X", OB_LTR303_I2C_ADDR);
}

static bool read_ltr303_once(uint16_t *out_lux)
{
    if (s_ltr_dev == NULL || out_lux == NULL) {
        return false;
    }
    uint8_t status = 0;
    if (i2c_read_regs(s_ltr_dev, 0x8C, &status, 1) != ESP_OK) {
        return false;
    }
    /* Bit 7 = invalid data, Bit 2 = new data available */
    if ((status & 0x80) != 0 || (status & 0x04) == 0) {
        return false;
    }
    uint8_t raw[4] = {0};
    if (i2c_read_regs(s_ltr_dev, 0x88, raw, sizeof(raw)) != ESP_OK) {
        return false;
    }
    /* CH1 (IR) at 0x88..0x89, CH0 (visible+IR) at 0x8A..0x8B (must read all 4 bytes) */
    uint16_t ch0 = (uint16_t)((uint16_t)raw[2] | ((uint16_t)raw[3] << 8));
    *out_lux = ch0;
    return true;
}

static void init_bme280_if_present(void)
{
    if (s_sts_bus == NULL) {
        return;
    }

    static const uint8_t addrs[2] = {OB_BME280_I2C_ADDR_1, OB_BME280_I2C_ADDR_2};
    for (int i = 0; i < 2; i++) {
        uint8_t addr = addrs[i];
        if (i2c_master_probe(s_sts_bus, addr, 30) != ESP_OK) {
            continue;
        }

        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addr,
            .scl_speed_hz = 400000,
        };
        i2c_master_dev_handle_t dev = NULL;
        if (i2c_master_bus_add_device(s_sts_bus, &dev_cfg, &dev) != ESP_OK) {
            continue;
        }

        uint8_t chip_id = 0;
        if (i2c_read_regs(dev, 0xD0, &chip_id, 1) != ESP_OK || chip_id != 0x60) {
            i2c_master_bus_rm_device(dev);
            continue;
        }

        /* Soft reset & wait for NVM copy */
        (void)i2c_write_reg(dev, 0xE0, 0xB6);
        vTaskDelay(pdMS_TO_TICKS(10));
        for (int tries = 0; tries < 20; tries++) {
            uint8_t st = 0;
            if (i2c_read_regs(dev, 0xF3, &st, 1) == ESP_OK && (st & 0x01) == 0) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }

        uint8_t c1[24] = {0};
        uint8_t h1 = 0;
        uint8_t c2[7] = {0};
        if (i2c_read_regs(dev, 0x88, c1, sizeof(c1)) != ESP_OK ||
            i2c_read_regs(dev, 0xA1, &h1, 1) != ESP_OK ||
            i2c_read_regs(dev, 0xE1, c2, sizeof(c2)) != ESP_OK) {
            i2c_master_bus_rm_device(dev);
            continue;
        }

        s_bme_calib.dig_T1 = (uint16_t)(c1[0] | ((uint16_t)c1[1] << 8));
        s_bme_calib.dig_T2 = (int16_t)(c1[2] | ((uint16_t)c1[3] << 8));
        s_bme_calib.dig_T3 = (int16_t)(c1[4] | ((uint16_t)c1[5] << 8));
        s_bme_calib.dig_P1 = (uint16_t)(c1[6] | ((uint16_t)c1[7] << 8));
        s_bme_calib.dig_P2 = (int16_t)(c1[8] | ((uint16_t)c1[9] << 8));
        s_bme_calib.dig_P3 = (int16_t)(c1[10] | ((uint16_t)c1[11] << 8));
        s_bme_calib.dig_P4 = (int16_t)(c1[12] | ((uint16_t)c1[13] << 8));
        s_bme_calib.dig_P5 = (int16_t)(c1[14] | ((uint16_t)c1[15] << 8));
        s_bme_calib.dig_P6 = (int16_t)(c1[16] | ((uint16_t)c1[17] << 8));
        s_bme_calib.dig_P7 = (int16_t)(c1[18] | ((uint16_t)c1[19] << 8));
        s_bme_calib.dig_P8 = (int16_t)(c1[20] | ((uint16_t)c1[21] << 8));
        s_bme_calib.dig_P9 = (int16_t)(c1[22] | ((uint16_t)c1[23] << 8));
        s_bme_calib.dig_H1 = h1;
        s_bme_calib.dig_H2 = (int16_t)(c2[0] | ((uint16_t)c2[1] << 8));
        s_bme_calib.dig_H3 = c2[2];
        s_bme_calib.dig_H4 = (int16_t)(((int16_t)(int8_t)c2[3] << 4) | (c2[4] & 0x0F));
        s_bme_calib.dig_H5 = (int16_t)(((int16_t)(int8_t)c2[5] << 4) | (c2[4] >> 4));
        s_bme_calib.dig_H6 = (int8_t)c2[6];

        /* Forced mode config: humidity x1, filter off, temp/press x1 */
        (void)i2c_write_reg(dev, 0xF2, 0x01);
        (void)i2c_write_reg(dev, 0xF5, 0x00);
        (void)i2c_write_reg(dev, 0xF4, 0x25);

        s_bme_dev = dev;
        ESP_LOGI(TAG, "Detected BME280 pressure/humidity sensor at 0x%02X", addr);
        return;
    }
}

static bool read_bme280_once(float *out_pressure_hpa, float *out_humidity_pct)
{
    if (s_bme_dev == NULL || out_pressure_hpa == NULL || out_humidity_pct == NULL) {
        return false;
    }

    if (i2c_write_reg(s_bme_dev, 0xF2, 0x01) != ESP_OK ||
        i2c_write_reg(s_bme_dev, 0xF4, 0x25) != ESP_OK) {
        return false;
    }

    for (int tries = 0; tries < 25; tries++) {
        vTaskDelay(pdMS_TO_TICKS(5));
        uint8_t st = 0;
        if (i2c_read_regs(s_bme_dev, 0xF3, &st, 1) == ESP_OK && (st & 0x08) == 0) {
            break;
        }
    }

    uint8_t raw[8] = {0};
    if (i2c_read_regs(s_bme_dev, 0xF7, raw, sizeof(raw)) != ESP_OK) {
        return false;
    }

    int32_t adc_P = ((int32_t)raw[0] << 12) | ((int32_t)raw[1] << 4) | ((int32_t)raw[2] >> 4);
    int32_t adc_T = ((int32_t)raw[3] << 12) | ((int32_t)raw[4] << 4) | ((int32_t)raw[5] >> 4);
    int32_t adc_H = ((int32_t)raw[6] << 8) | (int32_t)raw[7];
    if (adc_T == 0x80000 || adc_P == 0x80000 || adc_H == 0x8000) {
        return false;
    }

    /* Bosch compensation: temperature -> t_fine */
    int32_t tvar1 = ((((adc_T >> 3) - ((int32_t)s_bme_calib.dig_T1 << 1))) *
                     ((int32_t)s_bme_calib.dig_T2)) >> 11;
    int32_t tvar2 = (((((adc_T >> 4) - ((int32_t)s_bme_calib.dig_T1)) *
                       ((adc_T >> 4) - ((int32_t)s_bme_calib.dig_T1))) >> 12) *
                     ((int32_t)s_bme_calib.dig_T3)) >> 14;
    int32_t t_fine = tvar1 + tvar2;

    /* Pressure (Pa -> hPa) */
    int64_t p1 = ((int64_t)t_fine) - 128000;
    int64_t p2 = p1 * p1 * (int64_t)s_bme_calib.dig_P6;
    p2 = p2 + ((p1 * (int64_t)s_bme_calib.dig_P5) << 17);
    p2 = p2 + (((int64_t)s_bme_calib.dig_P4) << 35);
    p1 = ((p1 * p1 * (int64_t)s_bme_calib.dig_P3) >> 8) +
         ((p1 * (int64_t)s_bme_calib.dig_P2) << 12);
    p1 = (((((int64_t)1) << 47) + p1) * ((int64_t)s_bme_calib.dig_P1)) >> 33;
    if (p1 == 0) {
        return false;
    }
    int64_t p = 1048576 - adc_P;
    p = (((p << 31) - p2) * 3125) / p1;
    p1 = (((int64_t)s_bme_calib.dig_P9) * (p >> 13) * (p >> 13)) >> 25;
    p2 = (((int64_t)s_bme_calib.dig_P8) * p) >> 19;
    p = ((p + p1 + p2) >> 8) + (((int64_t)s_bme_calib.dig_P7) << 4);
    float pressure_hpa = ((float)p / 256.0f) / 100.0f;

    /* Humidity (%RH) */
    int32_t h1 = t_fine - (int32_t)76800;
    int32_t h2 = (int32_t)(adc_H << 14);
    int32_t h3 = (int32_t)(((int32_t)s_bme_calib.dig_H4) << 20);
    int32_t h4 = ((int32_t)s_bme_calib.dig_H5) * h1;
    int32_t h5 = (((h2 - h3) - h4) + (int32_t)16384) >> 15;
    h2 = (h1 * ((int32_t)s_bme_calib.dig_H6)) >> 10;
    h3 = (h1 * ((int32_t)s_bme_calib.dig_H3)) >> 11;
    h4 = ((h2 * (h3 + (int32_t)32768)) >> 10) + (int32_t)2097152;
    h2 = ((h4 * ((int32_t)s_bme_calib.dig_H2)) + 8192) >> 14;
    h3 = h5 * h2;
    h4 = ((h3 >> 15) * (h3 >> 15)) >> 7;
    h5 = h3 - ((h4 * ((int32_t)s_bme_calib.dig_H1)) >> 4);
    if (h5 < 0) h5 = 0;
    if (h5 > 419430400) h5 = 419430400;
    float humidity_pct = (float)(uint32_t)(h5 >> 12) / 1024.0f;

    *out_pressure_hpa = pressure_hpa;
    *out_humidity_pct = humidity_pct;
    return true;
}

esp_err_t sts35_init_pins(int sda_gpio, int scl_gpio)
{
    if (s_sts_bus == NULL) {
        i2c_master_bus_config_t bus_cfg = {
            .i2c_port = I2C_NUM_1,
            .sda_io_num = sda_gpio,
            .scl_io_num = scl_gpio,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_sts_bus);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed creating sensor I2C bus (SDA=%d SCL=%d): %s",
                     sda_gpio, scl_gpio, esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "Sensor I2C bus ready (SDA=%d SCL=%d)", sda_gpio, scl_gpio);
        }
    }

    if (s_sts_bus != NULL) {
        if (s_sts_dev == NULL && i2c_master_probe(s_sts_bus, OB_STS35_I2C_ADDR, 30) == ESP_OK) {
            i2c_device_config_t dev_cfg = {
                .dev_addr_length = I2C_ADDR_BIT_LEN_7,
                .device_address = OB_STS35_I2C_ADDR,
                .scl_speed_hz = 400000,
            };
            if (i2c_master_bus_add_device(s_sts_bus, &dev_cfg, &s_sts_dev) == ESP_OK) {
                ESP_LOGI(TAG, "Detected STS35 #1 at 0x%02X (offset=%.1f C)",
                         OB_STS35_I2C_ADDR, OB_STS35_MAIN_OFFSET_C);
            }
        }
        if (s_sts2_dev == NULL && i2c_master_probe(s_sts_bus, OB_STS35_EXT_I2C_ADDR, 30) == ESP_OK) {
            i2c_device_config_t dev_cfg = {
                .dev_addr_length = I2C_ADDR_BIT_LEN_7,
                .device_address = OB_STS35_EXT_I2C_ADDR,
                .scl_speed_hz = 400000,
            };
            if (i2c_master_bus_add_device(s_sts_bus, &dev_cfg, &s_sts2_dev) == ESP_OK) {
                ESP_LOGI(TAG, "Detected external STS35 #2 at 0x%02X", OB_STS35_EXT_I2C_ADDR);
            }
        }
        if (s_ltr_dev == NULL) {
            init_ltr303_if_present();
        }
        if (s_bme_dev == NULL) {
            init_bme280_if_present();
        }
    }

    if (s_tsens == NULL) {
        temperature_sensor_config_t tcfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
        if (temperature_sensor_install(&tcfg, &s_tsens) == ESP_OK) {
            if (temperature_sensor_enable(s_tsens) != ESP_OK) {
                temperature_sensor_uninstall(s_tsens);
                s_tsens = NULL;
            }
        }
    }

    return (s_sts_dev != NULL || s_sts2_dev != NULL || s_ltr_dev != NULL ||
            s_bme_dev != NULL || s_tsens != NULL)
               ? ESP_OK
               : ESP_ERR_NOT_FOUND;
}

esp_err_t sts35_init(void)
{
    return sts35_init_pins(CONFIG_OB_PIN_STS35_SDA, CONFIG_OB_PIN_STS35_SCL);
}

esp_err_t sts35_read_once(float *out_temp_c)
{
    float temp_c = 0.0f;
    esp_err_t err = read_sts35_dev(s_sts_dev, OB_STS35_MAIN_OFFSET_C, &temp_c);
    if (err != ESP_OK) {
        return err;
    }

    portENTER_CRITICAL(&s_snap_mux);
    s_snapshot.temp_c = temp_c;
    s_snapshot.has_temp = true;
    portEXIT_CRITICAL(&s_snap_mux);

    if (out_temp_c != NULL) {
        *out_temp_c = temp_c;
    }
    return ESP_OK;
}

bool sts35_get_last_temp(float *out_temp_c)
{
    bool has = false;
    float temp = 0.0f;
    portENTER_CRITICAL(&s_snap_mux);
    has = s_snapshot.has_temp;
    temp = s_snapshot.temp_c;
    portEXIT_CRITICAL(&s_snap_mux);
    if (!has) {
        return false;
    }
    if (out_temp_c != NULL) {
        *out_temp_c = temp;
    }
    return true;
}

void ob_sensors_get_snapshot(ob_sensors_snapshot_t *out)
{
    if (out == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_snap_mux);
    *out = s_snapshot;
    portEXIT_CRITICAL(&s_snap_mux);
}

static void poll_all_sensors_once(void)
{
    ob_sensors_snapshot_t next;
    ob_sensors_get_snapshot(&next);

    float t1 = 0.0f;
    if (s_sts_dev != NULL && read_sts35_dev(s_sts_dev, OB_STS35_MAIN_OFFSET_C, &t1) == ESP_OK) {
        next.has_temp = true;
        next.temp_c = t1;
    }

    float t2 = 0.0f;
    if (s_sts2_dev != NULL && read_sts35_dev(s_sts2_dev, 0.0f, &t2) == ESP_OK) {
        next.has_temp2 = true;
        next.temp2_c = t2;
    }

    uint16_t lux = 0;
    if (s_ltr_dev != NULL && read_ltr303_once(&lux)) {
        next.has_lux = true;
        next.lux = lux;
    }

    float press = 0.0f, hum = 0.0f;
    if (s_bme_dev != NULL && read_bme280_once(&press, &hum)) {
        next.has_bme280 = true;
        next.pressure_hpa = press;
        next.humidity_pct = hum;
    }

    float chip_c = 0.0f;
    if (s_tsens != NULL && temperature_sensor_get_celsius(s_tsens, &chip_c) == ESP_OK) {
        next.has_chip_temp = true;
        next.chip_temp_c = chip_c;
    }

    portENTER_CRITICAL(&s_snap_mux);
    s_snapshot = next;
    portEXIT_CRITICAL(&s_snap_mux);

    if (s_cb != NULL && (next.has_temp || next.has_chip_temp)) {
        s_cb(next.has_temp ? next.temp_c : next.chip_temp_c, s_cb_ctx);
    }
}

static void sts35_poll_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(500));
    while (1) {
        poll_all_sensors_once();
        vTaskDelay(pdMS_TO_TICKS(OB_STS35_POLL_MS));
    }
}

esp_err_t sts35_start_polling(ob_sts35_sample_cb_t cb, void *ctx)
{
    s_cb = cb;
    s_cb_ctx = ctx;
    BaseType_t ok = xTaskCreatePinnedToCore(sts35_poll_task, "ob_sts35", 3584, NULL, 3, NULL, 0);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
