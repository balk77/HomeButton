#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "display_spi.h"
#include "esp_err.h"
#include "i2c_mcp23008.h"
#include "lvgl.h"
#include "ws2812.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize cJSON allocator hooks (PSRAM on V2, internal heap on V1) and mutex.
 */
esp_err_t ob_config_init(void);

/**
 * @brief Parse and activate a full ui.config JSON string (either {"v":1,"type":"ui.config","payload":{...}}
 *        or direct payload object). Thread-safe across Core 0 and Core 1.
 */
esp_err_t ob_config_set_json(const char *json_str, size_t len);

/**
 * @brief Return active config_rev (0 if no config loaded yet).
 */
int ob_config_get_rev(void);

/**
 * @brief Return number of pages in active ui.config, and resolve page index by id.
 */
int ob_config_get_page_count(void);
int ob_config_find_page_index(const char *page_id);
bool ob_config_get_page_id(int page_idx, char *out_id, size_t out_sz);
bool ob_config_get_page_name(int page_idx, char *out_name, size_t out_sz);

/**
 * @brief Lock/unlock the active cJSON tree while reading widgets/bars on Core 1.
 */
bool ob_config_lock(void);
void ob_config_unlock(void);

/**
 * @brief Access global and page layers (must hold ob_config_lock()).
 */
const cJSON *ob_config_get_global_locked(void);
const cJSON *ob_config_get_page_locked(int page_idx);
bool ob_config_get_page_name_locked(int page_idx, char *out_name, size_t out_sz);

/**
 * @brief Resolve bar slot: page.bars[slot] ?? global.bars[slot].
 *        Returns NULL if unset or explicitly blanked with JSON null on page.
 */
const cJSON *ob_config_resolve_bar_locked(int page_idx, const char *slot_name);

/**
 * @brief Resolve button action: page.buttons[slot][gesture] ?? global.buttons[slot][gesture].
 */
const cJSON *ob_config_resolve_button_locked(
    int page_idx,
    const char *slot_name,
    const char *gesture
);

/**
 * @brief Thread-safe query for i2c_mcp23008 zero-lag gesture FSM.
 */
bool ob_config_has_double_binding(int page_idx, uint8_t slot_idx, ob_btn_side_t side);

/**
 * @brief Resolve merged 13-LED array: page.leds[n] ?? global.leds[n].
 */
void ob_config_resolve_leds(int page_idx, ob_rgb_t out_leds[OB_WS2812_LED_COUNT]);

/**
 * @brief Extract brightness/idle policy from global.brightness.
 */
void ob_config_get_brightness(ob_brightness_cfg_t *out_cfg);

/**
 * @brief Format slot index + side ("bar1_l", "bar2_r", "main_l") cleanly.
 */
void ob_config_slot_name(uint8_t slot_idx, ob_btn_side_t side, char *out_name, size_t out_sz);

/**
 * @brief Collect unique icon asset_ids used on global + page_idx (for V1 SRAM pruning).
 */
size_t ob_config_collect_page_icons(int page_idx, char out_ids[][33], size_t max_ids);

/**
 * @brief Merge patched fields into a bar slot in the active RAM config tree so
 *        page switches reflect dynamic icon/text patches received off-page.
 */
void ob_config_patch_bar_slot(const char *page_id, const char *slot_name, const cJSON *patch_obj);

/**
 * @brief Merge patched fields into a main-display widget in the active RAM config
 *        tree so page switches and full redraws reflect the latest sensor/widget patches.
 */
void ob_config_patch_widget(const char *page_id, const char *widget_id, const cJSON *patch_obj);

/**
 * @brief Parse "#RRGGBB" into lv_color_t and/or ob_rgb_t.
 */
bool ob_config_parse_hex_color(const char *hex, lv_color_t *out_lv, ob_rgb_t *out_rgb);

#ifdef __cplusplus
}
#endif
