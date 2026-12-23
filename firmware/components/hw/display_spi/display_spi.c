#include "display_spi.h"

#include <math.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "display_spi";

/* Display Controller Commands */
#define CMD_SWRESET 0x01
#define CMD_SLPOUT  0x11
#define CMD_NORON   0x13
#define CMD_INVOFF  0x20
#define CMD_INVON   0x21
#define CMD_DISPON  0x29
#define CMD_CASET   0x2A
#define CMD_RASET   0x2B
#define CMD_RAMWR   0x2C
#define CMD_MADCTL  0x36
#define CMD_COLMOD  0x3A
#define CMD_FRMCTR1 0xB1
#define CMD_FRMCTR2 0xB2
#define CMD_FRMCTR3 0xB3
#define CMD_INVCTR  0xB4
#define CMD_PWCTR1  0xC0
#define CMD_PWCTR2  0xC1
#define CMD_PWCTR3  0xC2
#define CMD_PWCTR4  0xC3
#define CMD_PWCTR5  0xC4
#define CMD_VMCTR1  0xC5
#define CMD_GMCTRP1 0xE0
#define CMD_GMCTRN1 0xE1

/* LEDC Backlight Channels */
#define BL_LEDC_MODE      LEDC_LOW_SPEED_MODE
#define BL_LEDC_TIMER     LEDC_TIMER_0
#define BL_LEDC_RES       LEDC_TIMER_10_BIT
#define BL_LEDC_MAX_DUTY  ((1U << 10) - 1U)
#define BL_CH_MAIN        LEDC_CHANNEL_0
#define BL_CH_BARS        LEDC_CHANNEL_1

static spi_device_handle_t s_spi_main_dev = NULL;
static spi_device_handle_t s_spi_bar_dev = NULL;
static SemaphoreHandle_t s_spi_cs_sem = NULL;
static bool s_dma_in_flight = false;
static spi_device_handle_t s_dma_dev = NULL;
static uint8_t s_dma_slot = 0;
static uint8_t s_dma_cs_mask = 0;
static spi_transaction_t s_dma_txn;
static uint8_t *s_dma_buf = NULL;
static ob_mcp_topology_t s_topology;
static int s_spi_clk_gpio = CONFIG_OB_PIN_SPI_CLK;
static int s_spi_mosi_gpio = CONFIG_OB_PIN_SPI_MOSI;
static int s_spi_dc_gpio = CONFIG_OB_PIN_DC;
static ob_brightness_cfg_t s_bl_cfg = {
    .main_pct = 85,
    .bars_pct = 70,
    .idle_timeout_s = 0,
    .main_dim_pct = 15,
    .bars_dim_pct = 10,
    .led_idle_scale = 0.0f,
    .wake_consumes_press = false,
};
static bool s_main_on = true;
static bool s_bars_on = true;
static uint8_t s_main_pct = 85;
static uint8_t s_bars_pct = 70;
static bool s_ha_main_override = false;
static bool s_ha_bars_override = false;

#define BL_GAMMA_MAIN 1.8f
#define BL_GAMMA_BARS 1.5f

static uint8_t bars_max_pct_for_hw(void)
{
    /* Match orig_fw scaling: 70% for V2 LEDs, 75% for V1 LEDs */
    return s_topology.led_v2 ? 70U : 75U;
}

static uint32_t pct_to_duty(uint8_t pct, uint8_t max_pct, float gamma)
{
    if (pct == 0U) {
        return 0U;
    }
    if (pct > 100U) {
        pct = 100U;
    }
    if (max_pct > 100U) {
        max_pct = 100U;
    }
    float scaled = ((float)pct * (float)max_pct) / 10000.0f; /* 0.0 .. 1.0 */
    float corrected = powf(scaled, gamma);
    uint32_t duty = (uint32_t)(corrected * (float)BL_LEDC_MAX_DUTY + 0.5f);
    if (duty == 0U) {
        duty = 1U;
    }
    if (duty > BL_LEDC_MAX_DUTY) {
        duty = BL_LEDC_MAX_DUTY;
    }
    return duty;
}

static void apply_backlight_levels(uint8_t main_pct, uint8_t bars_pct)
{
    ledc_set_duty(BL_LEDC_MODE, BL_CH_MAIN, pct_to_duty(main_pct, CONFIG_OB_BL_MAIN_MAX_PCT, BL_GAMMA_MAIN));
    ledc_update_duty(BL_LEDC_MODE, BL_CH_MAIN);
    ledc_set_duty(BL_LEDC_MODE, BL_CH_BARS, pct_to_duty(bars_pct, bars_max_pct_for_hw(), BL_GAMMA_BARS));
    ledc_update_duty(BL_LEDC_MODE, BL_CH_BARS);
}

static esp_err_t init_backlights(void)
{
    ledc_timer_config_t timer_cfg = {
        .speed_mode = BL_LEDC_MODE,
        .duty_resolution = BL_LEDC_RES,
        .timer_num = BL_LEDC_TIMER,
        .freq_hz = CONFIG_OB_BL_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer_cfg);
    if (err != ESP_OK) {
        return err;
    }

    ledc_channel_config_t ch_main = {
        .gpio_num = CONFIG_OB_PIN_BL_MAIN,
        .speed_mode = BL_LEDC_MODE,
        .channel = BL_CH_MAIN,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = BL_LEDC_TIMER,
        .duty = pct_to_duty(s_main_on ? s_main_pct : 0, CONFIG_OB_BL_MAIN_MAX_PCT, BL_GAMMA_MAIN),
        .hpoint = 0,
#if CONFIG_OB_BL_INVERTED
        .flags.output_invert = 1,
#endif
    };
    err = ledc_channel_config(&ch_main);
    if (err != ESP_OK) {
        return err;
    }

    ledc_channel_config_t ch_bars = {
        .gpio_num = CONFIG_OB_PIN_BL_BARS,
        .speed_mode = BL_LEDC_MODE,
        .channel = BL_CH_BARS,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = BL_LEDC_TIMER,
        .duty = pct_to_duty(s_bars_on ? s_bars_pct : 0, bars_max_pct_for_hw(), BL_GAMMA_BARS),
        .hpoint = 0,
#if CONFIG_OB_BL_INVERTED
        .flags.output_invert = 1,
#endif
    };
    return ledc_channel_config(&ch_bars);
}

static inline bool slot_is_main(uint8_t slot_idx)
{
    return (s_topology.display_slot >= 0 && slot_idx == (uint8_t)s_topology.display_slot);
}

static inline spi_device_handle_t spi_dev_for_slot(uint8_t slot_idx)
{
    return slot_is_main(slot_idx) ? s_spi_main_dev : s_spi_bar_dev;
}

static esp_err_t set_display_cs(uint8_t slot_idx, uint8_t cs_mask, bool selected)
{
    if (!i2c_mcp23008_acquire_bus(pdMS_TO_TICKS(100))) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = i2c_mcp23008_set_cs_unlocked(slot_idx, cs_mask, selected);
    i2c_mcp23008_release_bus();
    return err;
}

static esp_err_t spi_send_raw(spi_device_handle_t dev, bool is_data, const void *buf, size_t len, bool use_dma)
{
    if (len == 0) {
        return ESP_OK;
    }
    gpio_set_level(s_spi_dc_gpio, is_data ? 1 : 0);

    spi_transaction_t txn = {0};
    txn.length = len * 8;
    txn.tx_buffer = buf;

    if (use_dma) {
        return spi_device_transmit(dev, &txn);
    }
    return spi_device_polling_transmit(dev, &txn);
}

static esp_err_t send_cmd(uint8_t slot_idx, uint8_t cs_mask, uint8_t cmd, const uint8_t *data, size_t len)
{
    if (s_spi_cs_sem == NULL || xSemaphoreTake(s_spi_cs_sem, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    spi_device_handle_t dev = spi_dev_for_slot(slot_idx);
    esp_err_t err = set_display_cs(slot_idx, cs_mask, true);
    if (err == ESP_OK) {
        err = spi_send_raw(dev, false, &cmd, 1, false);
    }
    if (err == ESP_OK && data != NULL && len > 0) {
        err = spi_send_raw(dev, true, data, len, false);
    }
    esp_err_t cs_err = set_display_cs(slot_idx, cs_mask, false);
    xSemaphoreGive(s_spi_cs_sem);
    return (err != ESP_OK) ? err : cs_err;
}

static uint8_t ili9341_madctl_for_rotation(int rotation_deg)
{
    /* Native ILI9341 240x320 rotated to 320x240 landscape:
     * 0 deg   -> MV (0x20)
     * 180 deg -> MY | MX | MV (0xE0) (mounted inverted in top housing)
     */
    uint8_t madctl = (rotation_deg == 0) ? 0xA0U : 0x60U;
#if CONFIG_OB_MAIN_BGR
    madctl |= 0x08U;
#endif
    return madctl;
}

static uint8_t st7735s_madctl_for_rotation(int rotation_deg)
{
    /* Native ST7735S 80x160:
     * 0 deg   -> 0x00
     * 90 deg  -> MX | MV (0x60) (right bar landscape 160x80)
     * 180 deg -> MY | MX (0xC0)
     * 270 deg -> MY | MV (0xA0) (left bar landscape 160x80)
     */
    uint8_t madctl = 0xA0U;
    switch (rotation_deg) {
    case 0:   madctl = 0x00U; break;
    case 90:  madctl = 0x60U; break;
    case 180: madctl = 0xC0U; break;
    case 270: madctl = 0xA0U; break;
    default:  madctl = 0xA0U; break;
    }
#if CONFIG_OB_BAR_BGR
    madctl |= 0x08U;
#endif
    return madctl;
}

static esp_err_t config_ili9341_main(uint8_t slot_idx)
{
    const uint8_t cs = OB_MCP_CS_LEFT_MAIN;
    const uint8_t madctl = ili9341_madctl_for_rotation(CONFIG_OB_MAIN_ROTATION);
    const uint8_t colmod = 0x55; /* 16-bit RGB565 */
    ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(slot_idx, cs, CMD_MADCTL, &madctl, 1));
    ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(slot_idx, cs, CMD_COLMOD, &colmod, 1));
    bool invert_main = s_topology.display_v2;
#if CONFIG_OB_MAIN_INVERT
    invert_main = true;
#endif
    ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(slot_idx, cs, invert_main ? CMD_INVON : CMD_INVOFF, NULL, 0));
    ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(slot_idx, cs, CMD_NORON, NULL, 0));
    return send_cmd(slot_idx, cs, CMD_DISPON, NULL, 0);
}

static esp_err_t config_st7735s_bar(uint8_t slot_idx, ob_btn_side_t side)
{
    typedef struct {
        uint8_t cmd;
        uint8_t len;
        uint8_t data[16];
    } st7735s_init_cmd_t;

    /* Vendor ST7735S power, frame-rate, VCOM, and gamma calibration (160x80 mini panel) */
    static const st7735s_init_cmd_t st7735s_power_gamma_cmds[] = {
        {CMD_FRMCTR1, 3, {0x01, 0x2C, 0x2D}},
        {CMD_FRMCTR2, 3, {0x01, 0x2C, 0x2D}},
        {CMD_FRMCTR3, 6, {0x01, 0x2C, 0x2D, 0x01, 0x2C, 0x2D}},
        {CMD_INVCTR,  1, {0x07}},
        {CMD_PWCTR1,  3, {0xA2, 0x02, 0x84}},
        {CMD_PWCTR2,  1, {0xC5}},
        {CMD_PWCTR3,  2, {0x0A, 0x00}},
        {CMD_PWCTR4,  2, {0x8A, 0x2A}},
        {CMD_PWCTR5,  2, {0x8A, 0xEE}},
        {CMD_VMCTR1,  1, {0x0E}},
        {CMD_GMCTRP1, 16, {0x02, 0x1C, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2D,
                           0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10}},
        {CMD_GMCTRN1, 16, {0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D,
                           0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10}},
    };

    const uint8_t cs_mask = (side == OB_BTN_SIDE_LEFT) ? OB_MCP_CS_LEFT_MAIN : OB_MCP_CS_RIGHT;
    const int rotation = (side == OB_BTN_SIDE_LEFT)
                             ? CONFIG_OB_BAR_LEFT_ROTATION
                             : CONFIG_OB_BAR_RIGHT_ROTATION;

    for (size_t i = 0; i < sizeof(st7735s_power_gamma_cmds) / sizeof(st7735s_power_gamma_cmds[0]); i++) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(
            send_cmd(slot_idx,
                     cs_mask,
                     st7735s_power_gamma_cmds[i].cmd,
                     st7735s_power_gamma_cmds[i].data,
                     st7735s_power_gamma_cmds[i].len));
    }

    const uint8_t madctl = st7735s_madctl_for_rotation(rotation);
    const uint8_t colmod = 0x05; /* 16-bit RGB565 */
    ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(slot_idx, cs_mask, CMD_MADCTL, &madctl, 1));
    ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(slot_idx, cs_mask, CMD_COLMOD, &colmod, 1));
#if CONFIG_OB_BAR_INVERT
    ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(slot_idx, cs_mask, CMD_INVON, NULL, 0));
#else
    ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(slot_idx, cs_mask, CMD_INVOFF, NULL, 0));
#endif
    ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(slot_idx, cs_mask, CMD_NORON, NULL, 0));
    return send_cmd(slot_idx, cs_mask, CMD_DISPON, NULL, 0);
}

static void init_all_displays_parallel(void)
{
    /* Phase 1: Issue SWRESET (0x01) to every display, then wait once (150 ms). */
    if (s_topology.display_slot >= 0) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd((uint8_t)s_topology.display_slot, OB_MCP_CS_LEFT_MAIN, CMD_SWRESET, NULL, 0));
    }
    for (uint8_t b = 0; b < s_topology.bar_count; b++) {
        uint8_t bslot = s_topology.bar_slots[b];
        ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(bslot, OB_MCP_CS_LEFT_MAIN, CMD_SWRESET, NULL, 0));
        ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(bslot, OB_MCP_CS_RIGHT, CMD_SWRESET, NULL, 0));
    }
    vTaskDelay(pdMS_TO_TICKS(150));

    /* Phase 2: Issue SLPOUT (0x11) to every display, then wait once (120 ms). */
    if (s_topology.display_slot >= 0) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd((uint8_t)s_topology.display_slot, OB_MCP_CS_LEFT_MAIN, CMD_SLPOUT, NULL, 0));
    }
    for (uint8_t b = 0; b < s_topology.bar_count; b++) {
        uint8_t bslot = s_topology.bar_slots[b];
        ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(bslot, OB_MCP_CS_LEFT_MAIN, CMD_SLPOUT, NULL, 0));
        ESP_ERROR_CHECK_WITHOUT_ABORT(send_cmd(bslot, OB_MCP_CS_RIGHT, CMD_SLPOUT, NULL, 0));
    }
    vTaskDelay(pdMS_TO_TICKS(120));

    /* Phase 3: Configure registers & DISPON (0x29) on every display. */
    if (s_topology.display_slot >= 0) {
        uint8_t dslot = (uint8_t)s_topology.display_slot;
        bool invert_main = s_topology.display_v2;
#if CONFIG_OB_MAIN_INVERT
        invert_main = true;
#endif
        ESP_LOGI(TAG, "Initializing main 320x240 display on slot %u (CLK=%d MOSI=%d DC=%d 40MHz rot=%d display_v2=%d invert=%d)",
                 dslot, s_spi_clk_gpio, s_spi_mosi_gpio, s_spi_dc_gpio,
                 CONFIG_OB_MAIN_ROTATION, s_topology.display_v2 ? 1 : 0, invert_main ? 1 : 0);
        ESP_ERROR_CHECK_WITHOUT_ABORT(config_ili9341_main(dslot));
    }

    for (uint8_t b = 0; b < s_topology.bar_count; b++) {
        uint8_t bslot = s_topology.bar_slots[b];
        ESP_LOGI(TAG, "Initializing ST7735S bar %u (slot %u) displays (26MHz offsets %d,%d rot L=%d R=%d)",
                 (unsigned)(b + 1U), bslot, CONFIG_OB_BAR_X_OFFSET, CONFIG_OB_BAR_Y_OFFSET,
                 CONFIG_OB_BAR_LEFT_ROTATION, CONFIG_OB_BAR_RIGHT_ROTATION);
        ESP_ERROR_CHECK_WITHOUT_ABORT(config_st7735s_bar(bslot, OB_BTN_SIDE_LEFT));
        ESP_ERROR_CHECK_WITHOUT_ABORT(config_st7735s_bar(bslot, OB_BTN_SIDE_RIGHT));
    }
}

esp_err_t display_spi_init(const ob_mcp_topology_t *topology, const ob_brightness_cfg_t *brightness_cfg)
{
    return display_spi_init_pins(
        CONFIG_OB_PIN_SPI_CLK,
        CONFIG_OB_PIN_SPI_MOSI,
        CONFIG_OB_PIN_DC,
        topology,
        brightness_cfg
    );
}

esp_err_t display_spi_init_pins(
    int clk_gpio,
    int mosi_gpio,
    int dc_gpio,
    const ob_mcp_topology_t *topology,
    const ob_brightness_cfg_t *brightness_cfg)
{
    s_spi_clk_gpio = clk_gpio;
    s_spi_mosi_gpio = mosi_gpio;
    s_spi_dc_gpio = dc_gpio;

    if (topology != NULL) {
        s_topology = *topology;
    } else {
        s_topology = i2c_mcp23008_get_topology();
    }

    if (brightness_cfg != NULL) {
        s_bl_cfg = *brightness_cfg;
        if (!s_ha_main_override) {
            s_main_pct = s_bl_cfg.main_pct;
            s_main_on = (s_main_pct > 0);
        }
        if (!s_ha_bars_override) {
            s_bars_pct = s_bl_cfg.bars_pct;
            s_bars_on = (s_bars_pct > 0);
        }
    }

    /* Configure DC pin (GPIO37 is never selected on Octal-PSRAM builds). */
    gpio_config_t dc_cfg = {
        .pin_bit_mask = (1ULL << s_spi_dc_gpio),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&dc_cfg);
    if (err != ESP_OK) {
        return err;
    }
    gpio_set_level(s_spi_dc_gpio, 0);

    if (s_spi_cs_sem == NULL) {
        s_spi_cs_sem = xSemaphoreCreateBinary();
        if (s_spi_cs_sem == NULL) {
            return ESP_ERR_NO_MEM;
        }
        xSemaphoreGive(s_spi_cs_sem);
    }

    if (s_dma_buf == NULL) {
        s_dma_buf = heap_caps_malloc(CONFIG_OB_LVGL_BUF_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (s_dma_buf == NULL) {
            ESP_LOGE(TAG, "Failed allocating %d byte DMA draw buffer", CONFIG_OB_LVGL_BUF_BYTES);
            return ESP_ERR_NO_MEM;
        }
    }

    if (s_spi_main_dev == NULL || s_spi_bar_dev == NULL) {
        spi_bus_config_t bus_cfg = {
            .mosi_io_num = s_spi_mosi_gpio,
            .miso_io_num = -1,
            .sclk_io_num = s_spi_clk_gpio,
            .quadwp_io_num = -1,
            .quadhd_io_num = -1,
            .max_transfer_sz = CONFIG_OB_LVGL_BUF_BYTES + 64,
        };
        err = spi_bus_initialize(SPI2_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "Failed initializing SPI2_HOST: %s", esp_err_to_name(err));
            return err;
        }

        if (s_spi_main_dev == NULL) {
            spi_device_interface_config_t main_cfg = {
                .clock_speed_hz = 40 * 1000 * 1000,
                .mode = 0,
                .spics_io_num = -1, /* Hardware CS is driven via MCP23008 */
                .queue_size = 4,
            };
            err = spi_bus_add_device(SPI2_HOST, &main_cfg, &s_spi_main_dev);
            if (err != ESP_OK) {
                return err;
            }
        }

        if (s_spi_bar_dev == NULL) {
            spi_device_interface_config_t bar_cfg = {
                .clock_speed_hz = 26 * 1000 * 1000,
                .mode = 0,
                .spics_io_num = -1, /* Hardware CS is driven via MCP23008 */
                .queue_size = 4,
            };
            err = spi_bus_add_device(SPI2_HOST, &bar_cfg, &s_spi_bar_dev);
            if (err != ESP_OK) {
                return err;
            }
        }
    }

    init_all_displays_parallel();

    err = init_backlights();
    if (err != ESP_OK) {
        return err;
    }

    return ESP_OK;
}

uint8_t *display_spi_get_dma_buffer(size_t *out_bytes)
{
    if (out_bytes != NULL) {
        *out_bytes = CONFIG_OB_LVGL_BUF_BYTES;
    }
    return s_dma_buf;
}

void display_spi_get_dma_buffers(uint8_t **out_buf1, uint8_t **out_buf2, size_t *out_each_bytes)
{
#if CONFIG_SPIRAM
    if (s_dma_buf != NULL && CONFIG_OB_LVGL_BUF_BYTES >= 30720) {
        size_t half = (CONFIG_OB_LVGL_BUF_BYTES / 2U) & ~((size_t)3U);
        if (out_buf1 != NULL) *out_buf1 = s_dma_buf;
        if (out_buf2 != NULL) *out_buf2 = s_dma_buf + half;
        if (out_each_bytes != NULL) *out_each_bytes = half;
        return;
    }
#endif
    if (out_buf1 != NULL) *out_buf1 = s_dma_buf;
    if (out_buf2 != NULL) *out_buf2 = NULL;
    if (out_each_bytes != NULL) *out_each_bytes = CONFIG_OB_LVGL_BUF_BYTES;
}

esp_err_t display_spi_flush_wait(void)
{
    if (!s_dma_in_flight) {
        return ESP_OK;
    }
    spi_transaction_t *rtrans = NULL;
    esp_err_t err = spi_device_get_trans_result(s_dma_dev, &rtrans, portMAX_DELAY);
    esp_err_t cs_err = set_display_cs(s_dma_slot, s_dma_cs_mask, false);
    s_dma_in_flight = false;
    s_dma_dev = NULL;
    if (s_spi_cs_sem != NULL) {
        xSemaphoreGive(s_spi_cs_sem);
    }
    return (err != ESP_OK) ? err : cs_err;
}

esp_err_t display_spi_flush_async(
    uint8_t slot_idx,
    ob_btn_side_t side,
    uint16_t x1,
    uint16_t y1,
    uint16_t x2,
    uint16_t y2,
    const uint16_t *pixels_rgb565)
{
    if (slot_idx >= s_topology.mcp_count || pixels_rgb565 == NULL || x2 < x1 || y2 < y1) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_dma_in_flight) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(display_spi_flush_wait());
    }
    if (s_spi_cs_sem == NULL || xSemaphoreTake(s_spi_cs_sem, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    bool is_main = slot_is_main(slot_idx);
    spi_device_handle_t dev = is_main ? s_spi_main_dev : s_spi_bar_dev;
    uint16_t x_off = is_main ? 0 : (uint16_t)CONFIG_OB_BAR_X_OFFSET;
    uint16_t y_off = is_main ? 0 : (uint16_t)CONFIG_OB_BAR_Y_OFFSET;

    uint16_t xa = (uint16_t)(x1 + x_off);
    uint16_t xb = (uint16_t)(x2 + x_off);
    uint16_t ya = (uint16_t)(y1 + y_off);
    uint16_t yb = (uint16_t)(y2 + y_off);

    uint8_t caset[4] = {(uint8_t)(xa >> 8), (uint8_t)xa, (uint8_t)(xb >> 8), (uint8_t)xb};
    uint8_t raset[4] = {(uint8_t)(ya >> 8), (uint8_t)ya, (uint8_t)(yb >> 8), (uint8_t)yb};

    uint8_t cs_mask = (is_main || side == OB_BTN_SIDE_LEFT)
                          ? OB_MCP_CS_LEFT_MAIN
                          : OB_MCP_CS_RIGHT;

    size_t px_count = (size_t)(x2 - x1 + 1U) * (size_t)(y2 - y1 + 1U);
    size_t byte_len = px_count * sizeof(uint16_t);

    /* Acquire I2C mutex only for CS toggle — release before SPI transfers so button polling isn't blocked. */
    esp_err_t err = set_display_cs(slot_idx, cs_mask, true);
    if (err == ESP_OK) {
        uint8_t cmd = CMD_CASET;
        err = spi_send_raw(dev, false, &cmd, 1, false);
        if (err == ESP_OK) err = spi_send_raw(dev, true, caset, sizeof(caset), false);
    }
    if (err == ESP_OK) {
        uint8_t cmd = CMD_RASET;
        err = spi_send_raw(dev, false, &cmd, 1, false);
        if (err == ESP_OK) err = spi_send_raw(dev, true, raset, sizeof(raset), false);
    }
    if (err == ESP_OK) {
        uint8_t cmd = CMD_RAMWR;
        err = spi_send_raw(dev, false, &cmd, 1, false);
    }
    if (err == ESP_OK) {
        gpio_set_level(s_spi_dc_gpio, 1);
        memset(&s_dma_txn, 0, sizeof(s_dma_txn));
        s_dma_txn.length = byte_len * 8U;
        s_dma_txn.tx_buffer = pixels_rgb565;
        err = spi_device_queue_trans(dev, &s_dma_txn, portMAX_DELAY);
        if (err == ESP_OK) {
            s_dma_in_flight = true;
            s_dma_dev = dev;
            s_dma_slot = slot_idx;
            s_dma_cs_mask = cs_mask;
            return ESP_OK;
        }
    }

    (void)set_display_cs(slot_idx, cs_mask, false);
    xSemaphoreGive(s_spi_cs_sem);
    return err;
}

esp_err_t display_spi_flush(
    uint8_t slot_idx,
    ob_btn_side_t side,
    uint16_t x1,
    uint16_t y1,
    uint16_t x2,
    uint16_t y2,
    const uint16_t *pixels_rgb565)
{
    esp_err_t err = display_spi_flush_async(slot_idx, side, x1, y1, x2, y2, pixels_rgb565);
    if (err != ESP_OK) {
        return err;
    }
    return display_spi_flush_wait();
}

esp_err_t display_spi_fill_screen(uint8_t slot_idx, ob_btn_side_t side, uint16_t rgb565)
{
    if (s_dma_buf == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint16_t w = (slot_idx == 0) ? OB_MAIN_WIDTH : OB_BAR_WIDTH;
    uint16_t h = (slot_idx == 0) ? OB_MAIN_HEIGHT : OB_BAR_HEIGHT;
    uint16_t swapped = (uint16_t)((rgb565 >> 8) | (rgb565 << 8));

    size_t max_px_chunk = CONFIG_OB_LVGL_BUF_BYTES / sizeof(uint16_t);
    uint16_t rows_per_chunk = (uint16_t)(max_px_chunk / w);
    if (rows_per_chunk == 0) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint16_t *buf16 = (uint16_t *)s_dma_buf;
    size_t fill_px = (size_t)rows_per_chunk * w;
    for (size_t i = 0; i < fill_px; i++) {
        buf16[i] = swapped;
    }

    for (uint16_t y = 0; y < h; y = (uint16_t)(y + rows_per_chunk)) {
        uint16_t y2 = (uint16_t)(y + rows_per_chunk - 1U);
        if (y2 >= h) {
            y2 = (uint16_t)(h - 1U);
        }
        esp_err_t err = display_spi_flush(slot_idx, side, 0, y, (uint16_t)(w - 1U), y2, buf16);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t test_fill_rect(
    uint8_t slot_idx,
    ob_btn_side_t side,
    uint16_t x1,
    uint16_t y1,
    uint16_t x2,
    uint16_t y2,
    uint16_t rgb565,
    uint16_t *buf16,
    size_t buf_px)
{
    uint16_t w = (uint16_t)(x2 - x1 + 1U);
    uint16_t h = (uint16_t)(y2 - y1 + 1U);
    uint16_t rows_per_chunk = (uint16_t)(buf_px / w);
    if (rows_per_chunk == 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (rows_per_chunk > h) {
        rows_per_chunk = h;
    }

    uint16_t swapped = (uint16_t)((rgb565 >> 8) | (rgb565 << 8));
    size_t fill_px = (size_t)w * (size_t)rows_per_chunk;
    for (size_t i = 0; i < fill_px; i++) {
        buf16[i] = swapped;
    }

    for (uint16_t y = y1; y <= y2; ) {
        uint16_t chunk_y2 = (uint16_t)(y + rows_per_chunk - 1U);
        if (chunk_y2 > y2) {
            chunk_y2 = y2;
        }
        esp_err_t err = display_spi_flush(slot_idx, side, x1, y, x2, chunk_y2, buf16);
        if (err != ESP_OK) {
            return err;
        }
        if (chunk_y2 == y2) {
            break;
        }
        y = (uint16_t)(chunk_y2 + 1U);
    }
    return ESP_OK;
}

static esp_err_t test_draw_border_1px(
    uint8_t slot_idx,
    ob_btn_side_t side,
    uint16_t width,
    uint16_t height,
    uint16_t rgb565,
    uint16_t *buf16,
    size_t buf_px)
{
    esp_err_t err = test_fill_rect(slot_idx, side, 0, 0, (uint16_t)(width - 1U), 0, rgb565, buf16, buf_px);
    if (err != ESP_OK) return err;
    err = test_fill_rect(slot_idx, side, 0, (uint16_t)(height - 1U), (uint16_t)(width - 1U), (uint16_t)(height - 1U), rgb565, buf16, buf_px);
    if (err != ESP_OK) return err;
    err = test_fill_rect(slot_idx, side, 0, 0, 0, (uint16_t)(height - 1U), rgb565, buf16, buf_px);
    if (err != ESP_OK) return err;
    return test_fill_rect(slot_idx, side, (uint16_t)(width - 1U), 0, (uint16_t)(width - 1U), (uint16_t)(height - 1U), rgb565, buf16, buf_px);
}

esp_err_t display_spi_run_test_pattern(void)
{
    if (s_spi_main_dev == NULL || s_spi_bar_dev == NULL) {
        ESP_LOGE(TAG, "Test pattern failed: SPI display driver not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    display_spi_notify_activity();

    ESP_LOGI(TAG, "Running raw SPI test pattern: CLK=%d MOSI=%d DC=%d dummy_cs=%d mcp_count=%u bar_count=%u",
             CONFIG_OB_PIN_SPI_CLK, CONFIG_OB_PIN_SPI_MOSI, CONFIG_OB_PIN_DC,
             CONFIG_OB_PIN_SPI_DUMMY_CS, s_topology.mcp_count, s_topology.bar_count);

    const size_t buf_px = 40U * 40U;
    uint16_t *buf16 = heap_caps_malloc(buf_px * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (buf16 == NULL) {
        ESP_LOGE(TAG, "Test pattern failed: could not allocate %zu-byte DMA buffer", buf_px * sizeof(uint16_t));
        return ESP_ERR_NO_MEM;
    }

    const uint16_t COL_BLACK  = 0x0000;
    const uint16_t COL_WHITE  = 0xFFFF;
    const uint16_t COL_RED    = 0xF800;
    const uint16_t COL_GREEN  = 0x07E0;
    const uint16_t COL_BLUE   = 0x001F;
    const uint16_t COL_YELLOW = 0xFFE0;

    esp_err_t overall_err = ESP_OK;

    if (s_topology.display_slot >= 0) {
        uint8_t dslot = (uint8_t)s_topology.display_slot;
        uint8_t olat_cur = i2c_mcp23008_get_olat_shadow(dslot);
        uint8_t olat_sel = (uint8_t)(olat_cur & (uint8_t)(~OB_MCP_CS_LEFT_MAIN));
        uint8_t olat_desel = (uint8_t)(olat_cur | OB_MCP_CS_LEFT_MAIN);
        ESP_LOGI(TAG, "Test pattern main display (320x240): slot=%u mcp_addr=0x%02X cs_mask=0x%02X (bit 5) olat_select=0x%02X olat_deselect=0x%02X",
                 dslot, s_topology.addrs[dslot], OB_MCP_CS_LEFT_MAIN, olat_sel, olat_desel);

        esp_err_t e_bg = test_fill_rect(dslot, OB_BTN_SIDE_LEFT, 0, 0, OB_MAIN_WIDTH - 1U, OB_MAIN_HEIGHT - 1U, COL_BLACK, buf16, buf_px);
        esp_err_t e_border = test_draw_border_1px(dslot, OB_BTN_SIDE_LEFT, OB_MAIN_WIDTH, OB_MAIN_HEIGHT, COL_WHITE, buf16, buf_px);
        esp_err_t e_tl = test_fill_rect(dslot, OB_BTN_SIDE_LEFT, 1, 1, 40, 40, COL_RED, buf16, buf_px);
        esp_err_t e_tr = test_fill_rect(dslot, OB_BTN_SIDE_LEFT, OB_MAIN_WIDTH - 41U, 1, OB_MAIN_WIDTH - 2U, 40, COL_GREEN, buf16, buf_px);
        esp_err_t e_bl = test_fill_rect(dslot, OB_BTN_SIDE_LEFT, 1, OB_MAIN_HEIGHT - 41U, 40, OB_MAIN_HEIGHT - 2U, COL_BLUE, buf16, buf_px);
        esp_err_t e_br = test_fill_rect(dslot, OB_BTN_SIDE_LEFT, OB_MAIN_WIDTH - 41U, OB_MAIN_HEIGHT - 41U, OB_MAIN_WIDTH - 2U, OB_MAIN_HEIGHT - 2U, COL_YELLOW, buf16, buf_px);

        ESP_LOGI(TAG, "Test pattern main results: bg=%s border=%s tl_red=%s tr_green=%s bl_blue=%s br_yellow=%s",
                 esp_err_to_name(e_bg), esp_err_to_name(e_border),
                 esp_err_to_name(e_tl), esp_err_to_name(e_tr),
                 esp_err_to_name(e_bl), esp_err_to_name(e_br));

        if (e_bg != ESP_OK) overall_err = e_bg;
        else if (e_border != ESP_OK) overall_err = e_border;
        else if (e_tl != ESP_OK) overall_err = e_tl;
        else if (e_tr != ESP_OK) overall_err = e_tr;
        else if (e_bl != ESP_OK) overall_err = e_bl;
        else if (e_br != ESP_OK) overall_err = e_br;
    } else {
        ESP_LOGW(TAG, "Test pattern skipped main display: no display MCP23008 detected");
        overall_err = ESP_ERR_NOT_FOUND;
    }

    if (s_topology.bar_count >= 1) {
        uint8_t bslot = s_topology.bar_slots[0];
        uint8_t olat_cur = i2c_mcp23008_get_olat_shadow(bslot);
        uint8_t olat_sel = (uint8_t)(olat_cur & (uint8_t)(~OB_MCP_CS_LEFT_MAIN));
        uint8_t olat_desel = (uint8_t)(olat_cur | OB_MCP_CS_LEFT_MAIN);
        ESP_LOGI(TAG, "Test pattern bar1_l ST7735S (160x80): slot=%u mcp_addr=0x%02X cs_mask=0x%02X (bit 5) olat_select=0x%02X olat_deselect=0x%02X",
                 bslot, s_topology.addrs[bslot], OB_MCP_CS_LEFT_MAIN, olat_sel, olat_desel);

        esp_err_t e_bar_bg = test_fill_rect(bslot, OB_BTN_SIDE_LEFT, 0, 0, OB_BAR_WIDTH - 1U, OB_BAR_HEIGHT - 1U, COL_BLUE, buf16, buf_px);
        esp_err_t e_bar_border = test_draw_border_1px(bslot, OB_BTN_SIDE_LEFT, OB_BAR_WIDTH, OB_BAR_HEIGHT, COL_WHITE, buf16, buf_px);

        ESP_LOGI(TAG, "Test pattern bar1_l results: bg_blue=%s border_white=%s",
                 esp_err_to_name(e_bar_bg), esp_err_to_name(e_bar_border));

        if (overall_err == ESP_OK) {
            overall_err = (e_bar_bg != ESP_OK) ? e_bar_bg : e_bar_border;
        }
    } else {
        ESP_LOGW(TAG, "Test pattern skipped bar1_l: bar_count=%u (< 1)", s_topology.bar_count);
    }

    free(buf16);
    ESP_LOGI(TAG, "Raw SPI test pattern complete: status=%s", esp_err_to_name(overall_err));
    return overall_err;
}

void display_spi_set_brightness_cfg(const ob_brightness_cfg_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    s_bl_cfg = *cfg;
    if (!s_ha_main_override) {
        s_main_pct = s_bl_cfg.main_pct;
        s_main_on = (s_main_pct > 0);
    }
    if (!s_ha_bars_override) {
        s_bars_pct = s_bl_cfg.bars_pct;
        s_bars_on = (s_bars_pct > 0);
    }
    apply_backlight_levels(s_main_on ? s_main_pct : 0, s_bars_on ? s_bars_pct : 0);
}

void display_spi_set_idle_callback(ob_idle_state_cb_t cb, void *ctx)
{
    (void)cb;
    (void)ctx;
}

void display_spi_set_main_light(bool on, int brightness_pct)
{
    s_ha_main_override = true;
    if (brightness_pct >= 0) {
        int clamped = (brightness_pct > 100) ? 100 : brightness_pct;
        if (clamped > 0) {
            s_main_pct = (uint8_t)clamped;
        } else {
            on = false;
        }
    }
    s_main_on = on;
    apply_backlight_levels(s_main_on ? s_main_pct : 0, s_bars_on ? s_bars_pct : 0);
}

void display_spi_set_bars_light(bool on, int brightness_pct)
{
    s_ha_bars_override = true;
    if (brightness_pct >= 0) {
        int clamped = (brightness_pct > 100) ? 100 : brightness_pct;
        if (clamped > 0) {
            s_bars_pct = (uint8_t)clamped;
        } else {
            on = false;
        }
    }
    s_bars_on = on;
    apply_backlight_levels(s_main_on ? s_main_pct : 0, s_bars_on ? s_bars_pct : 0);
}

void display_spi_get_main_light(bool *out_on, uint8_t *out_pct)
{
    if (out_on != NULL) *out_on = s_main_on;
    if (out_pct != NULL) *out_pct = s_main_pct;
}

void display_spi_get_bars_light(bool *out_on, uint8_t *out_pct)
{
    if (out_on != NULL) *out_on = s_bars_on;
    if (out_pct != NULL) *out_pct = s_bars_pct;
}

bool display_spi_notify_activity(void)
{
    return false;
}

bool display_spi_is_dimmed(void)
{
    return false;
}
