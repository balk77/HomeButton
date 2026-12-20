#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Logical LED count:
 *   0..11 : Bar 1..3 LEDs (4 per bar: L-front, L-back, R-front, R-back)
 *   12..19: Display V2 LEDs 0..7 (on Display V1, index 12 is optional status LED)
 * On Display V2 hardware, physical wire indices are [0..7]=Display V2, [8..19]=Bars 1..3.
 */
#define OB_WS2812_LED_COUNT 20

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} ob_rgb_t;

/**
 * @brief Configure hardware LED byte order and Display V2 +8 chain offset from MCP23008 signatures.
 *        Call before (or after) ws2812_init().
 *
 * @param grb_order  true = GRB byte order (V2 LEDs), false = RGB byte order (V1 LEDs).
 * @param display_v2 true = Display V2 module with 8 leading display LEDs (20 LEDs total, bars start at wire index 8).
 */
void ws2812_set_hw_config(bool grb_order, bool display_v2);

/**
 * @brief Initialize WS2812 NeoPixels on GPIO4 via ESP32-S3 RMT TX peripheral.
 */
esp_err_t ws2812_init(void);

/**
 * @brief Set baseline color for a single logical LED (0..19) and flush.
 */
esp_err_t ws2812_set_led(uint8_t index, ob_rgb_t color);

/**
 * @brief Read current baseline color for a single logical LED (0..19).
 */
esp_err_t ws2812_get_led(uint8_t index, ob_rgb_t *out_color);

/**
 * @brief Set baseline colors for all logical LEDs and flush.
 */
esp_err_t ws2812_set_all(const ob_rgb_t colors[OB_WS2812_LED_COUNT]);

/**
 * @brief Set brightness scaling factor (0.0..1.0) applied during idle dimming.
 */
esp_err_t ws2812_set_idle_scale(float scale);

/**
 * @brief Temporarily flash masked logical LEDs (bit i = LED i) and automatically restore baseline colors.
 */
esp_err_t ws2812_flash(uint32_t led_mask, ob_rgb_t color, uint32_t duration_ms);

#ifdef __cplusplus
}
#endif
