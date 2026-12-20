#include "ws2812.h"

#include <stdbool.h>
#include <string.h>
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "ws2812";

#define RMT_RES_HZ 10000000 /* 10 MHz -> 100 ns per tick */

static rmt_channel_handle_t s_rmt_chan = NULL;
static rmt_encoder_handle_t s_bytes_enc = NULL;
static SemaphoreHandle_t s_led_mutex = NULL;
static esp_timer_handle_t s_flash_timer = NULL;

static ob_rgb_t s_baseline[OB_WS2812_LED_COUNT];
static ob_rgb_t s_flash_color;
static uint32_t s_flash_mask = 0;
static float s_idle_scale = 1.0f;
static bool s_grb_order = false;
static bool s_display_v2 = false;

static uint8_t scale_chan(uint8_t val, float scale)
{
    if (scale <= 0.0f) {
        return 0;
    }
    if (scale >= 1.0f) {
        return val;
    }
    int scaled = (int)((float)val * scale + 0.5f);
    if (scaled < 0) return 0;
    if (scaled > 255) return 255;
    return (uint8_t)scaled;
}

static esp_err_t flush_leds_locked(void)
{
    if (s_rmt_chan == NULL || s_bytes_enc == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    const uint8_t wire_count = s_display_v2 ? 20U : 13U;
    uint8_t tx_buf[OB_WS2812_LED_COUNT * 3];
    memset(tx_buf, 0, sizeof(tx_buf));

    for (uint8_t i = 0; i < wire_count; i++) {
        bool flashed = (s_flash_mask & (1UL << i)) != 0;
        ob_rgb_t src = flashed ? s_flash_color : s_baseline[i];
        float scale = flashed ? 1.0f : s_idle_scale;

        /* On Display V2, physical chain is [0..7]=Display LEDs, [8..19]=Bar 1..3 LEDs.
         * Logical API keeps [0..11]=Bar 1..3 LEDs and [12..19]=Display V2 LEDs 0..7. */
        uint8_t wire_idx = i;
        if (s_display_v2) {
            wire_idx = (i < 12U) ? (uint8_t)(i + 8U) : (uint8_t)(i - 12U);
        }

        uint8_t r = scale_chan(src.r, scale);
        uint8_t g = scale_chan(src.g, scale);
        uint8_t b = scale_chan(src.b, scale);

        if (s_grb_order) {
            tx_buf[wire_idx * 3 + 0] = g;
            tx_buf[wire_idx * 3 + 1] = r;
            tx_buf[wire_idx * 3 + 2] = b;
        } else {
            tx_buf[wire_idx * 3 + 0] = r;
            tx_buf[wire_idx * 3 + 1] = g;
            tx_buf[wire_idx * 3 + 2] = b;
        }
    }

    rmt_transmit_config_t tx_cfg = {
        .loop_count = 0,
    };
    esp_err_t err = rmt_transmit(s_rmt_chan, s_bytes_enc, tx_buf, (size_t)wire_count * 3U, &tx_cfg);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(s_rmt_chan, 50);
    }
    return err;
}

void ws2812_set_hw_config(bool grb_order, bool display_v2)
{
    if (s_led_mutex != NULL && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_grb_order = grb_order;
        s_display_v2 = display_v2;
        if (s_rmt_chan != NULL) {
            ESP_ERROR_CHECK_WITHOUT_ABORT(flush_leds_locked());
        }
        xSemaphoreGive(s_led_mutex);
    } else {
        s_grb_order = grb_order;
        s_display_v2 = display_v2;
    }
    ESP_LOGI(TAG, "WS2812 hw config: order=%s wire_leds=%u bar_offset=%u",
             s_grb_order ? "GRB" : "RGB",
             s_display_v2 ? 20U : 13U,
             s_display_v2 ? 8U : 0U);
}

static void flash_restore_cb(void *arg)
{
    (void)arg;
    if (xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        s_flash_mask = 0;
        ESP_ERROR_CHECK_WITHOUT_ABORT(flush_leds_locked());
        xSemaphoreGive(s_led_mutex);
    }
}

esp_err_t ws2812_init(void)
{
    if (s_led_mutex == NULL) {
        s_led_mutex = xSemaphoreCreateMutex();
        if (s_led_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (s_rmt_chan == NULL) {
        rmt_tx_channel_config_t tx_cfg = {
            .clk_src = RMT_CLK_SRC_DEFAULT,
            .gpio_num = CONFIG_OB_PIN_WS2812,
            .mem_block_symbols = 64,
            .resolution_hz = RMT_RES_HZ,
            .trans_queue_depth = 4,
        };
        esp_err_t err = rmt_new_tx_channel(&tx_cfg, &s_rmt_chan);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed creating RMT TX channel: %s", esp_err_to_name(err));
            return err;
        }

        rmt_bytes_encoder_config_t enc_cfg = {
            .bit0 = {
                .level0 = 1,
                .duration0 = 4, /* 400 ns */
                .level1 = 0,
                .duration1 = 9, /* 900 ns */
            },
            .bit1 = {
                .level0 = 1,
                .duration0 = 8, /* 800 ns */
                .level1 = 0,
                .duration1 = 5, /* 500 ns */
            },
            .flags.msb_first = 1,
        };
        err = rmt_new_bytes_encoder(&enc_cfg, &s_bytes_enc);
        if (err != ESP_OK) {
            return err;
        }
        err = rmt_enable(s_rmt_chan);
        if (err != ESP_OK) {
            return err;
        }
    }

    if (s_flash_timer == NULL) {
        esp_timer_create_args_t timer_args = {
            .callback = flash_restore_cb,
            .name = "ob_led_flash",
        };
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_flash_timer));
    }

    memset(s_baseline, 0, sizeof(s_baseline));
    s_flash_mask = 0;
    s_idle_scale = 1.0f;
    return flush_leds_locked();
}

esp_err_t ws2812_set_led(uint8_t index, ob_rgb_t color)
{
    if (index >= OB_WS2812_LED_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    s_baseline[index] = color;
    esp_err_t err = flush_leds_locked();
    xSemaphoreGive(s_led_mutex);
    return err;
}

esp_err_t ws2812_get_led(uint8_t index, ob_rgb_t *out_color)
{
    if (index >= OB_WS2812_LED_COUNT || out_color == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_led_mutex != NULL && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        *out_color = s_baseline[index];
        xSemaphoreGive(s_led_mutex);
        return ESP_OK;
    }
    *out_color = s_baseline[index];
    return ESP_OK;
}

esp_err_t ws2812_set_all(const ob_rgb_t colors[OB_WS2812_LED_COUNT])
{
    if (colors == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    memcpy(s_baseline, colors, sizeof(s_baseline));
    esp_err_t err = flush_leds_locked();
    xSemaphoreGive(s_led_mutex);
    return err;
}

esp_err_t ws2812_set_idle_scale(float scale)
{
    if (xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (scale < 0.0f) scale = 0.0f;
    if (scale > 1.0f) scale = 1.0f;
    s_idle_scale = scale;
    esp_err_t err = flush_leds_locked();
    xSemaphoreGive(s_led_mutex);
    return err;
}

esp_err_t ws2812_flash(uint32_t led_mask, ob_rgb_t color, uint32_t duration_ms)
{
    if (xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    s_flash_mask = led_mask;
    s_flash_color = color;
    esp_err_t err = flush_leds_locked();
    xSemaphoreGive(s_led_mutex);

    if (err == ESP_OK && s_flash_timer != NULL) {
        esp_timer_stop(s_flash_timer);
        esp_timer_start_once(s_flash_timer, (uint64_t)duration_ms * 1000ULL);
    }
    return err;
}
