#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OB_FS_BASE_PATH      "/fs"
#define OB_FS_CONFIG_PATH    "/fs/config.json"
#define OB_FS_ICONS_DIR      "/fs/icons"
#define OB_OBIC_MAGIC        "OBIC"
#define OB_OBIC_HDR_LEN      41
#define OB_OBIC_FMT_A8       0x01
#define OB_OBIC_FMT_RGB565   0x02 /* v1.2 full-color byte-swapped RGB565 (w*h*2 bytes, e.g. 120x120 album art) */
#define OB_OBIC_FMT_RGB565A8 0x03 /* RGB565 + A8 (also accepted under 0x02 when payload == w*h*3) */

/**
 * @brief Mount LittleFS partition ("storage") at /fs and ensure /fs/icons exists.
 */
esp_err_t ob_storage_init(void);

/**
 * @brief Load /fs/config.json into a heap/PSRAM buffer (caller frees).
 */
esp_err_t ob_storage_load_config_json(char **out_json, size_t *out_len);

/**
 * @brief Persist ui.config JSON string atomically to /fs/config.json.
 */
esp_err_t ob_storage_save_config_json(const char *json, size_t len);

/**
 * @brief Delete /fs/config.json (used by GPIO9 factory reset).
 */
esp_err_t ob_storage_clear_config(void);

/**
 * @brief Validate a 41-byte OBIC binary frame, write /fs/icons/{asset_id}.bin,
 *        and update RAM/PSRAM cache if applicable.
 */
esp_err_t ob_storage_save_obic_frame(
    const uint8_t *frame,
    size_t frame_len,
    char *out_asset_id,
    size_t out_asset_id_sz
);

/**
 * @brief Validate a streamed OBIC temporary file header and atomically move it
 *        into /fs/icons/{asset_id}.bin without requiring a full-frame RAM buffer.
 */
esp_err_t ob_storage_commit_obic_file(
    const char *tmp_path,
    const uint8_t *hdr,
    size_t total_len,
    char *out_asset_id,
    size_t out_asset_id_sz
);

/**
 * @brief Validate a complete OBIC frame in memory and stage its pixel payload in
 *        RAM/PSRAM without touching LittleFS (used on V2 for transient media_cover_*).
 *        Core 1 promotes the staged entry safely on the next get_icon() after detach.
 */
esp_err_t ob_storage_stage_ram_icon(
    const uint8_t *frame,
    size_t frame_len,
    char *out_asset_id,
    size_t out_asset_id_sz
);

/**
 * @brief List all cached icon asset_ids present in /fs/icons/ (for device.hello).
 */
size_t ob_storage_list_cached_icons(char out_ids[][33], size_t max_count);

/**
 * @brief On V2 (CONFIG_SPIRAM), preload all cached .bin icons into PSRAM at boot.
 *        On V1 (!CONFIG_SPIRAM), this is a no-op (icons load per page).
 */
void ob_storage_preload_all_icons_v2(void);

/**
 * @brief Parse and validate a 41-byte OBIC binary header.
 */
esp_err_t ob_storage_parse_obic_header(
    const uint8_t *hdr,
    size_t payload_len,
    char out_id[33],
    uint16_t *out_w,
    uint16_t *out_h,
    uint8_t *out_fmt,
    lv_color_format_t *out_lv_cf,
    uint32_t *out_stride,
    size_t *out_px_bytes
);

/**
 * @brief Verify that /fs/icons/{asset_id}.bin exists and has a valid OBIC header
 *        without allocating a pixel buffer in RAM.
 */
bool ob_storage_stat_icon(
    const char *asset_id,
    uint16_t *out_w,
    uint16_t *out_h,
    lv_color_format_t *out_lv_cf
);

/**
 * @brief Look up or load an icon into RAM (internal SRAM on V1, PSRAM on V2).
 */
const lv_image_dsc_t *ob_storage_get_icon(const char *asset_id);

/**
 * @brief Evict an icon from the RAM/PSRAM cache on Core 1 after LVGL objects have
 *        been detached from its lv_image_dsc_t pointer, so the next get_icon() reloads
 *        the updated file from LittleFS cleanly without cross-core use-after-free.
 */
void ob_storage_invalidate_icon_cache(const char *asset_id);

/**
 * @brief On V1 (!CONFIG_SPIRAM), unload icons not in keep_ids to keep SRAM < 80 KB.
 */
void ob_storage_prune_icons_v1(const char *const *keep_ids, size_t keep_count);

#ifdef __cplusplus
}
#endif
