#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "display_spi.h"
#include "i2c_mcp23008.h"
#include "ob_config.h"
#include "ob_net.h"
#include "ob_storage.h"
#include "ob_ui.h"
#include "serial_provision.h"
#include "sts35.h"
#include "ws2812.h"

static const char *TAG = "homebutton_main";

#define OB_PIN_CONFIG_BTN    GPIO_NUM_9
#define OB_PIN_SPI_2026      GPIO_NUM_10
#define OB_PIN_V2_INDICATOR  GPIO_NUM_16

typedef struct {
    int mcp_sda;
    int mcp_scl;
    int sensor_sda;
    int sensor_scl;
    int spi_clk;
    int spi_mosi;
    int spi_dc;
    bool strap_v2_i2c;
    bool strap_spi_2026;
} ob_board_pins_t;

static ob_board_pins_t s_board_pins;
static ob_mcp_topology_t s_boot_topology;
static char s_boot_mac_colon[18] = "00:00:00:00:00:00";
static TaskHandle_t s_cfg_btn_task = NULL;

static void IRAM_ATTR config_btn_isr(void *arg)
{
    (void)arg;
    BaseType_t woken = pdFALSE;
    if (s_cfg_btn_task != NULL) {
        vTaskNotifyGiveFromISR(s_cfg_btn_task, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static void resolve_board_pins(ob_board_pins_t *out)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << OB_PIN_V2_INDICATOR) | (1ULL << OB_PIN_SPI_2026) | (1ULL << OB_PIN_CONFIG_BTN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_config(&io));
    vTaskDelay(pdMS_TO_TICKS(20));

    /* Straps are active-low (grounded = true) */
    bool v2_i2c_strap = (gpio_get_level(OB_PIN_V2_INDICATOR) == 0);
    bool spi_2026_strap = (gpio_get_level(OB_PIN_SPI_2026) == 0);

    out->strap_v2_i2c = v2_i2c_strap;
    out->strap_spi_2026 = spi_2026_strap;

#if CONFIG_SPIRAM
    /*
     * STRICT HARDWARE INVARIANT:
     * On Octal-PSRAM V2 builds, NEVER select or touch GPIO37 (PSRAM bus).
     * V2 boards always use SPI 5/6/7 and V2 I2C 1/2 (MCP) + 47/48 (Sensors),
     * including early V2 units that lack the GPIO16 pulldown strap.
     */
    out->mcp_sda = CONFIG_OB_PIN_I2C_SDA;
    out->mcp_scl = CONFIG_OB_PIN_I2C_SCL;
    out->sensor_sda = CONFIG_OB_PIN_STS35_SDA;
    out->sensor_scl = CONFIG_OB_PIN_STS35_SCL;
    out->spi_clk = CONFIG_OB_PIN_SPI_CLK;
    out->spi_mosi = CONFIG_OB_PIN_SPI_MOSI;
    out->spi_dc = CONFIG_OB_PIN_DC;
#else
    if (v2_i2c_strap) {
        out->mcp_sda = 1;
        out->mcp_scl = 2;
        out->sensor_sda = 47;
        out->sensor_scl = 48;
    } else {
        out->mcp_sda = 47;
        out->mcp_scl = 48;
        out->sensor_sda = 1;
        out->sensor_scl = 2;
    }

    if (spi_2026_strap) {
        out->spi_mosi = 5;
        out->spi_clk = 6;
        out->spi_dc = 7;
    } else {
        out->spi_mosi = CONFIG_OB_PIN_SPI_MOSI;
        out->spi_clk = CONFIG_OB_PIN_SPI_CLK;
        out->spi_dc = CONFIG_OB_PIN_DC;
    }
#endif

    ESP_LOGI(TAG, "Board pins: MCP_I2C=%d/%d SENS_I2C=%d/%d SPI(CLK=%d MOSI=%d DC=%d) straps(GPIO16=%d GPIO10=%d)",
             out->mcp_sda, out->mcp_scl, out->sensor_sda, out->sensor_scl,
             out->spi_clk, out->spi_mosi, out->spi_dc,
             v2_i2c_strap ? 1 : 0, spi_2026_strap ? 1 : 0);
}

static void flash_reset_leds(void)
{
    ob_rgb_t white = {.r = 0xFF, .g = 0xFF, .b = 0xFF};
    uint32_t all_mask = (1UL << OB_WS2812_LED_COUNT) - 1UL;
    for (int i = 0; i < 3; i++) {
        (void)ws2812_flash(all_mask, white, 150);
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

static void check_boot_factory_reset(void)
{
    if (gpio_get_level(OB_PIN_CONFIG_BTN) != 0) {
        return;
    }
    ESP_LOGW(TAG, "GPIO9 held at boot — hold 3 s for factory reset...");
    int held_ms = 0;
    while (gpio_get_level(OB_PIN_CONFIG_BTN) == 0) {
        vTaskDelay(pdMS_TO_TICKS(50));
        held_ms += 50;
        if (held_ms >= 3000) {
            ESP_LOGW(TAG, "Factory reset triggered via GPIO9! Clearing config & NVS...");
            (void)ob_storage_clear_config();
            (void)serial_provision_clear_nvs();
            flash_reset_leds();
            vTaskDelay(pdMS_TO_TICKS(300));
            esp_restart();
        }
    }
    ESP_LOGI(TAG, "GPIO9 released after %d ms — continuing normal boot", held_ms);
}

static void build_status_modal_body(char *buf, size_t buf_sz, int secs_left)
{
    char ip[20] = "0.0.0.0";
    int rssi = 0;
    bool is_eth = false;
    bool ws_ok = false;
    ob_net_get_status(ip, sizeof(ip), &rssi, &is_eth, &ws_ok);

    ob_sensors_snapshot_t snap = {0};
    ob_sensors_get_snapshot(&snap);

    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024U;
    size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024U;

    char sensor_line[96] = "Sensors: n/a";
    int pos = 0;
    if (snap.has_temp) {
        pos += snprintf(sensor_line + pos, sizeof(sensor_line) - (size_t)pos, "T1:%.1fC ", snap.temp_c);
    }
    if (snap.has_temp2 && pos < (int)sizeof(sensor_line) - 1) {
        pos += snprintf(sensor_line + pos, sizeof(sensor_line) - (size_t)pos, "T2:%.1fC ", snap.temp2_c);
    }
    if (snap.has_lux && pos < (int)sizeof(sensor_line) - 1) {
        pos += snprintf(sensor_line + pos, sizeof(sensor_line) - (size_t)pos, "Lux:%u ", (unsigned)snap.lux);
    }
    if (snap.has_bme280 && pos < (int)sizeof(sensor_line) - 1) {
        pos += snprintf(sensor_line + pos, sizeof(sensor_line) - (size_t)pos, "%.0fhPa %.0f%%",
                        snap.pressure_hpa, snap.humidity_pct);
    } else if (pos == 0 && snap.has_chip_temp) {
        snprintf(sensor_line, sizeof(sensor_line), "Chip: %.1fC", snap.chip_temp_c);
    }

    char net_line[64];
    if (is_eth) {
        snprintf(net_line, sizeof(net_line), "ETH: %s", ip);
    } else {
        snprintf(net_line, sizeof(net_line), "WiFi: %s (%ddBm)", ip, rssi);
    }

#if CONFIG_SPIRAM
    const char *hw = "V2";
#else
    const char *hw = "V1";
#endif
    snprintf(buf, buf_sz,
             "%s\n"
             "MAC: %s\n"
             "Studio: %s  FW: %s\n"
             "HW: %s Disp:%s LED:%s Bars:%u\n"
             "%s\n"
             "RAM: %uKB  PSRAM: %uKB\n"
             "(closes in %ds | hold 10s reset)",
             net_line,
             s_boot_mac_colon,
             ws_ok ? "Connected" : "Offline",
             OB_FW_VERSION,
             hw,
             s_boot_topology.display_v2 ? "V2" : "V1",
             s_boot_topology.led_v2 ? "GRB" : "RGB",
             (unsigned)s_boot_topology.bar_count,
             sensor_line,
             (unsigned)free_int,
             (unsigned)free_psram,
             secs_left);
}

static void config_button_task(void *arg)
{
    (void)arg;
    s_cfg_btn_task = xTaskGetCurrentTaskHandle();
    bool use_isr = false;
    esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err == ESP_OK || isr_err == ESP_ERR_INVALID_STATE) {
        if (gpio_set_intr_type(OB_PIN_CONFIG_BTN, GPIO_INTR_NEGEDGE) == ESP_OK &&
            gpio_isr_handler_add(OB_PIN_CONFIG_BTN, config_btn_isr, NULL) == ESP_OK) {
            use_isr = true;
        }
    }

    bool prev_pressed = false;
    int64_t press_start_ms = 0;
    bool modal_open = false;
    int64_t modal_close_ms = 0;
    int64_t last_refresh_ms = 0;
    bool in_reset_countdown = false;
    int last_countdown_sec = -1;

    while (1) {
        int64_t now_ms = esp_timer_get_time() / 1000LL;
        bool pressed = (gpio_get_level(OB_PIN_CONFIG_BTN) == 0);

        if (pressed && !prev_pressed) {
            press_start_ms = now_ms;
            in_reset_countdown = false;
            last_countdown_sec = -1;
        } else if (pressed && prev_pressed) {
            int64_t held_ms = now_ms - press_start_ms;
            if (held_ms >= 10000) {
                ESP_LOGW(TAG, "GPIO9 held 10 s — clearing Wi-Fi & Studio NVS and rebooting!");
                ob_ui_post_info_modal(true, "Resetting Wi-Fi", "Cleared Wi-Fi & Studio NVS.\nRebooting...");
                (void)serial_provision_clear_nvs();
                flash_reset_leds();
                vTaskDelay(pdMS_TO_TICKS(500));
                esp_restart();
            } else if (held_ms >= 3000) {
                in_reset_countdown = true;
                modal_open = false;
                int rem_s = (int)((10000 - held_ms + 999) / 1000);
                if (rem_s != last_countdown_sec) {
                    last_countdown_sec = rem_s;
                    char msg[128];
                    snprintf(msg, sizeof(msg),
                             "Hold button to clear Wi-Fi\n& Studio credentials.\n\nResetting in %d s...\n(Release to cancel)",
                             rem_s);
                    ob_ui_post_info_modal(true, "Wi-Fi Reset", msg);
                }
            }
        } else if (!pressed && prev_pressed) {
            int64_t held_ms = now_ms - press_start_ms;
            if (in_reset_countdown) {
                in_reset_countdown = false;
                ob_ui_post_info_modal(false, NULL, NULL);
            } else if (held_ms >= 40 && held_ms < 3000) {
                modal_open = !modal_open;
                if (modal_open) {
                    modal_close_ms = now_ms + 20000LL;
                    last_refresh_ms = 0; /* force immediate render */
                } else {
                    ob_ui_post_info_modal(false, NULL, NULL);
                }
            }
        }
        prev_pressed = pressed;

        if (modal_open && !in_reset_countdown) {
            if (now_ms >= modal_close_ms) {
                modal_open = false;
                ob_ui_post_info_modal(false, NULL, NULL);
            } else if (now_ms - last_refresh_ms >= 1000) {
                last_refresh_ms = now_ms;
                int secs_left = (int)((modal_close_ms - now_ms + 999) / 1000);
                char body[256];
                build_status_modal_body(body, sizeof(body), secs_left);
                ob_ui_post_info_modal(true, "HomeButton Status", body);
            }
        }

        if (use_isr && !pressed && !prev_pressed && !modal_open && !in_reset_countdown) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        } else {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        }
    }
}

static const char *gesture_name(ob_btn_gesture_t g)
{
    switch (g) {
    case OB_BTN_GESTURE_SHORT:
        return "short";
    case OB_BTN_GESTURE_LONG:
        return "long";
    case OB_BTN_GESTURE_DOUBLE:
        return "double";
    default:
        return "unknown";
    }
}

static void on_idle_change(bool dimmed, float led_idle_scale, void *ctx)
{
    (void)ctx;
    ESP_ERROR_CHECK_WITHOUT_ABORT(ws2812_set_idle_scale(dimmed ? led_idle_scale : 1.0f));
}

static bool on_wake_guard(void *ctx)
{
    (void)ctx;
    return display_spi_notify_activity();
}

static bool has_double_binding(uint8_t slot_idx, ob_btn_side_t side, void *ctx)
{
    (void)ctx;
    uint8_t logical_slot = i2c_mcp23008_slot_to_logical(slot_idx);
    return ob_config_has_double_binding(ob_ui_get_active_page_index(), logical_slot, side);
}

static void on_button_event(uint8_t slot_idx, ob_btn_side_t side, ob_btn_gesture_t gesture, void *ctx)
{
    (void)ctx;
    int page_idx = ob_ui_get_active_page_index();
    uint8_t logical_slot = i2c_mcp23008_slot_to_logical(slot_idx);
    char slot_name[16];
    char page_id[32] = {0};
    ob_config_slot_name(logical_slot, side, slot_name, sizeof(slot_name));
    ob_config_get_page_id(page_idx, page_id, sizeof(page_id));
    const char *g_str = gesture_name(gesture);

    uint32_t flash_mask = 0;
    ob_rgb_t flash_rgb = {.r = 0x38, .g = 0xBD, .b = 0xF8};
    char local_action[24] = {0};
    char target_page[32] = {0};

    if (ob_config_lock()) {
        const cJSON *btn = ob_config_resolve_button_locked(page_idx, slot_name, g_str);
        if (cJSON_IsObject(btn)) {
            const cJSON *leds = cJSON_GetObjectItemCaseSensitive(btn, "feedback_led");
            int n = cJSON_IsArray(leds) ? cJSON_GetArraySize(leds) : 0;
            for (int i = 0; i < n; i++) {
                const cJSON *idx_j = cJSON_GetArrayItem(leds, i);
                if (cJSON_IsNumber(idx_j) && idx_j->valueint >= 0 && idx_j->valueint < OB_WS2812_LED_COUNT) {
                    flash_mask |= (1UL << idx_j->valueint);
                }
            }
            const cJSON *fcol = cJSON_GetObjectItemCaseSensitive(btn, "flash_color");
            if (cJSON_IsString(fcol) && fcol->valuestring != NULL) {
                ob_config_parse_hex_color(fcol->valuestring, NULL, &flash_rgb);
            }
            const cJSON *loc = cJSON_GetObjectItemCaseSensitive(btn, "local");
            if (cJSON_IsString(loc) && loc->valuestring != NULL) {
                snprintf(local_action, sizeof(local_action), "%s", loc->valuestring);
            }
            const cJSON *tgt = cJSON_GetObjectItemCaseSensitive(btn, "target");
            if (cJSON_IsString(tgt) && tgt->valuestring != NULL) {
                snprintf(target_page, sizeof(target_page), "%s", tgt->valuestring);
            }
        }
        ob_config_unlock();
    }

    ESP_LOGI(TAG, "Button event: slot=%s gesture=%s page=%s local_action=%s",
             slot_name, g_str, page_id[0] ? page_id : "<none>",
             local_action[0] ? local_action : "<none>");

    if (flash_mask != 0) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(ws2812_flash(flash_mask, flash_rgb, 150));
    }

    if (strcmp(local_action, "page_prev") == 0) {
        ob_ui_post_page_switch(NULL, -1, false);
    } else if (strcmp(local_action, "page_next") == 0) {
        ob_ui_post_page_switch(NULL, 1, false);
    } else if (strcmp(local_action, "page_goto") == 0 && target_page[0] != '\0') {
        ob_ui_post_page_switch(target_page, 0, false);
    }

    ob_net_publish_button_event(slot_name, g_str, page_id);
}

static void on_sts35_sample(float temp_c, void *ctx)
{
    (void)ctx;
    char page_id[32] = {0};
    ob_config_get_page_id(ob_ui_get_active_page_index(), page_id, sizeof(page_id));
    ob_net_publish_telemetry(temp_c, page_id);
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(ob_config_init());
    ESP_ERROR_CHECK(ob_storage_init());
    ob_storage_preload_all_icons_v2();

    resolve_board_pins(&s_board_pins);

#if CONFIG_SPIRAM
    const char *board_rev = "v2";
    size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
#else
    const char *board_rev = "v1";
    size_t psram_free = 0;
#endif
    ESP_LOGI(TAG, "HomeButton booting (board=%s, dc_gpio=%d, psram_free=%zu)",
             board_rev, s_board_pins.spi_dc, psram_free);

    ob_mcp_topology_t topology = {0};
    ESP_ERROR_CHECK(i2c_mcp23008_init_pins(s_board_pins.mcp_sda, s_board_pins.mcp_scl, &topology));
    s_boot_topology = topology;
    ws2812_set_hw_config(topology.led_v2, topology.display_v2);
    ESP_ERROR_CHECK(ws2812_init());

    /* Hold GPIO9 for 3 s at boot to wipe config.json + Wi-Fi/Studio NVS */
    check_boot_factory_reset();

    /* Cold-boot render from /fs/config.json before Wi-Fi connects */
    char *saved_cfg = NULL;
    size_t saved_cfg_len = 0;
    if (ob_storage_load_config_json(&saved_cfg, &saved_cfg_len) == ESP_OK) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(ob_config_set_json(saved_cfg, saved_cfg_len));
        free(saved_cfg);
    }

    ob_provision_cfg_t prov_cfg = {0};
    ESP_ERROR_CHECK_WITHOUT_ABORT(serial_provision_load_nvs(&prov_cfg));
    ESP_ERROR_CHECK(serial_provision_start_listener());

    uint8_t sta_mac[6] = {0};
    char mac_compact[13] = {0};
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_read_mac(sta_mac, ESP_MAC_WIFI_STA));
    snprintf(s_boot_mac_colon, sizeof(s_boot_mac_colon), "%02X:%02X:%02X:%02X:%02X:%02X",
             sta_mac[0], sta_mac[1], sta_mac[2], sta_mac[3], sta_mac[4], sta_mac[5]);
    snprintf(mac_compact, sizeof(mac_compact), "%02x%02x%02x%02x%02x%02x",
             sta_mac[0], sta_mac[1], sta_mac[2], sta_mac[3], sta_mac[4], sta_mac[5]);

    ob_brightness_cfg_t bl_cfg;
    ob_config_get_brightness(&bl_cfg);
    ESP_ERROR_CHECK(display_spi_init_pins(
        s_board_pins.spi_clk, s_board_pins.spi_mosi, s_board_pins.spi_dc, &topology, &bl_cfg));
    display_spi_set_idle_callback(on_idle_change, NULL);

    /* Core 1: LVGL 9 multi-display engine */
    ob_ui_set_boot_context(prov_cfg.provisioned, s_boot_mac_colon, mac_compact);
    ESP_ERROR_CHECK(ob_ui_init(&topology));

    /* Core 0: Sensors (STS35 #1/#2, LTR-303, BME280, chip temp), GPIO9 button, MCP poller, ETH/Wi-Fi */
    if (sts35_init_pins(s_board_pins.sensor_sda, s_board_pins.sensor_scl) == ESP_OK) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(sts35_start_polling(on_sts35_sample, NULL));
    }

    xTaskCreatePinnedToCore(config_button_task, "ob_cfg_btn", 3072, NULL, 3, NULL, 0);

    ob_mcp_button_hooks_t btn_hooks = {
        .on_event = on_button_event,
        .has_double_binding = has_double_binding,
        .on_wake_guard = on_wake_guard,
        .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(i2c_mcp23008_start_button_poller(&btn_hooks));
    ESP_ERROR_CHECK(ob_net_start(&prov_cfg, &topology));
}
