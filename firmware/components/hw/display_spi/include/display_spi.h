#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "i2c_mcp23008.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OB_MAIN_WIDTH   320
#define OB_MAIN_HEIGHT  240
#define OB_BAR_WIDTH    160
#define OB_BAR_HEIGHT   80

typedef void (*ob_idle_state_cb_t)(bool dimmed, float led_idle_scale, void *ctx);

typedef struct {
    uint8_t main_pct;           /* Active main backlight 0..100 */
    uint8_t bars_pct;           /* Active bars backlight 0..100 */
    uint16_t idle_timeout_s;    /* 0 disables idle dimming */
    uint8_t main_dim_pct;       /* Dimmed main backlight 0..100 */
    uint8_t bars_dim_pct;       /* Dimmed bars backlight 0..100 */
    float led_idle_scale;       /* WS2812 scale factor while dimmed (0.0..1.0) */
    bool wake_consumes_press;   /* Swallow first button press when waking from dim */
} ob_brightness_cfg_t;

/**
 * @brief Initialize shared SPI bus (V1: CLK=36/MOSI=35/DC=37, V2: CLK=6/MOSI=5/DC=7, Dummy CS=38),
 *        LEDC PWM backlights (GPIO3 main, GPIO46 bars, 500 Hz inverted), shared DMA draw buffer,
 *        and all discovered displays (ILI9341 main + 2*bar_count ST7735S bars).
 */
esp_err_t display_spi_init(const ob_mcp_topology_t *topology, const ob_brightness_cfg_t *brightness_cfg);

/**
 * @brief Initialize shared SPI display bus on explicit runtime-strapped CLK/MOSI/DC GPIOs.
 */
esp_err_t display_spi_init_pins(
    int clk_gpio,
    int mosi_gpio,
    int dc_gpio,
    const ob_mcp_topology_t *topology,
    const ob_brightness_cfg_t *brightness_cfg
);

/**
 * @brief Return the shared internal DMA draw buffer (CONFIG_OB_LVGL_BUF_BYTES).
 */
uint8_t *display_spi_get_dma_buffer(size_t *out_bytes);

/**
 * @brief Return LVGL internal DMA draw buffer(s). On V2 (CONFIG_SPIRAM), splits the
 *        30 KB DMA pool into two 15 KB buffers for overlapped async DMA rendering;
 *        on V1, returns a single 15 KB buffer (out_buf2 = NULL).
 */
void display_spi_get_dma_buffers(uint8_t **out_buf1, uint8_t **out_buf2, size_t *out_each_bytes);

/**
 * @brief Flush an RGB565 pixel rectangle synchronously to main or bar display.
 */
esp_err_t display_spi_flush(
    uint8_t slot_idx,
    ob_btn_side_t side,
    uint16_t x1,
    uint16_t y1,
    uint16_t x2,
    uint16_t y2,
    const uint16_t *pixels_rgb565
);

/**
 * @brief Queue an asynchronous SPI DMA pixel flush (must be completed via display_spi_flush_wait()).
 */
esp_err_t display_spi_flush_async(
    uint8_t slot_idx,
    ob_btn_side_t side,
    uint16_t x1,
    uint16_t y1,
    uint16_t x2,
    uint16_t y2,
    const uint16_t *pixels_rgb565
);

/**
 * @brief Wait for any in-flight async SPI DMA flush to finish and deassert its CS pin.
 */
esp_err_t display_spi_flush_wait(void);

/**
 * @brief Fill a display solid color (useful for boot bring-up / blanking).
 */
esp_err_t display_spi_fill_screen(uint8_t slot_idx, ob_btn_side_t side, uint16_t rgb565);

/**
 * @brief Bypass LVGL and draw a raw SPI diagnostic test pattern onto main ILI9341 (320x240)
 *        and bar 1 left ST7735S (160x80), logging GPIO/MCP23008 CS/OLAT details and esp_err_t.
 */
esp_err_t display_spi_run_test_pattern(void);

/**
 * @brief Update backlight configuration (no automatic timeout dimming).
 */
void display_spi_set_brightness_cfg(const ob_brightness_cfg_t *cfg);
void display_spi_set_idle_callback(ob_idle_state_cb_t cb, void *ctx);

/**
 * @brief Control main (GPIO3) or bars (GPIO46) backlight directly (used by HA MQTT light entities).
 *        Pass brightness_pct < 0 to preserve the last non-zero brightness level.
 */
void display_spi_set_main_light(bool on, int brightness_pct);
void display_spi_set_bars_light(bool on, int brightness_pct);
void display_spi_get_main_light(bool *out_on, uint8_t *out_pct);
void display_spi_get_bars_light(bool *out_on, uint8_t *out_pct);

/**
 * @brief Notify user button activity (returns false; dimming is managed via HA light entities).
 */
bool display_spi_notify_activity(void);

/**
 * @brief Return whether the displays are currently dimmed.
 */
bool display_spi_is_dimmed(void);

#ifdef __cplusplus
}
#endif
