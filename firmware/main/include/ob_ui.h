#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"
#include "i2c_mcp23008.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Set boot provisioning state and MAC strings shown on splash screens
 *        when no ui.config has been pushed yet.
 */
void ob_ui_set_boot_context(bool provisioned, const char *mac_colon, const char *mac_compact);

/**
 * @brief Initialize LVGL 9 multi-display engine (1 main + 2*bar_count mini-displays)
 *        sharing one DMA SRAM buffer, and start the Core 1 rendering task.
 */
esp_err_t ob_ui_init(const ob_mcp_topology_t *topology);

/**
 * @brief Return current active page index (0-based).
 */
int ob_ui_get_active_page_index(void);

/**
 * @brief Enqueue an orange "receiving config/sync data" indicator dot on Core 1.
 */
esp_err_t ob_ui_post_sync_receiving(void);

/**
 * @brief Enqueue a full config reload (called from Core 0 after ui.config arrives).
 */
esp_err_t ob_ui_post_reload_config(void);

/**
 * @brief Enqueue a ui.patch payload (takes ownership of patch_root; freed on Core 1).
 */
esp_err_t ob_ui_post_patch(cJSON *patch_root);

/**
 * @brief Enqueue a page switch by id (or relative delta +/-1 when page_id == NULL).
 */
esp_err_t ob_ui_post_page_switch(const char *page_id, int delta, bool wake);

/**
 * @brief Enqueue link status indicator update (connected vs disconnected).
 */
esp_err_t ob_ui_post_link_status(bool connected);

/**
 * @brief Enqueue icon/cover refresh notification after an OBIC binary frame finishes caching.
 *        Pass the updated asset_id (or NULL for a full UI refresh).
 */
esp_err_t ob_ui_post_icon_ready(const char *asset_id);

/**
 * @brief Load a diagnostic solid dark-blue LVGL screen with large centered white built-in
 *        Montserrat text, force an immediate refresh on Core 1, and log flush callback count.
 */
esp_err_t ob_ui_show_test_text(const char *text);

/**
 * @brief Show, update, or dismiss the on-screen "OTA Update in Progress" modal on Core 1.
 */
esp_err_t ob_ui_post_ota_status(bool active, uint8_t pct, const char *status_text);

/**
 * @brief Show, update, or dismiss the on-screen system info / reset overlay modal on Core 1.
 */
esp_err_t ob_ui_post_info_modal(bool show, const char *title, const char *body);

#ifdef __cplusplus
}
#endif
