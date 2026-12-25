#include "ob_storage.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "ob_storage";

#define MAX_LOADED_ICONS     64
#define MAX_RAM_STAGED_ICONS 4

typedef struct {
    bool in_use;
    char asset_id[33];
    lv_image_dsc_t dsc;
    uint8_t *pixels;
} ob_icon_slot_t;

static ob_icon_slot_t s_icon_cache[MAX_LOADED_ICONS];
static ob_icon_slot_t s_ram_staged[MAX_RAM_STAGED_ICONS];
static SemaphoreHandle_t s_icon_mutex = NULL;

static void *alloc_asset_mem(size_t sz)
{
#if CONFIG_SPIRAM
    void *ptr = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ptr != NULL) {
        return ptr;
    }
#endif
    return malloc(sz);
}

static bool is_safe_asset_id(const char *id)
{
    if (id == NULL || id[0] == '\0' || strlen(id) > 32) {
        return false;
    }
    for (size_t i = 0; id[i] != '\0'; i++) {
        char c = id[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) {
            return false;
        }
    }
    if (strstr(id, "..") != NULL) {
        return false;
    }
    return true;
}

esp_err_t ob_storage_init(void)
{
    if (s_icon_mutex == NULL) {
        s_icon_mutex = xSemaphoreCreateMutex();
        if (s_icon_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    esp_vfs_littlefs_conf_t conf = {
        .base_path = OB_FS_BASE_PATH,
        .partition_label = "storage",
        .format_if_mount_failed = true,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed mounting LittleFS: %s", esp_err_to_name(err));
        return err;
    }

    struct stat st = {0};
    if (stat(OB_FS_ICONS_DIR, &st) != 0) {
        mkdir(OB_FS_ICONS_DIR, 0755);
    }

    size_t total = 0, used = 0;
    if (esp_littlefs_info("storage", &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "LittleFS mounted at %s (%zu / %zu bytes used)", OB_FS_BASE_PATH, used, total);
    }
    return ESP_OK;
}

esp_err_t ob_storage_load_config_json(char **out_json, size_t *out_len)
{
    if (out_json == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_json = NULL;
    if (out_len != NULL) {
        *out_len = 0;
    }

    FILE *f = fopen(OB_FS_CONFIG_PATH, "rb");
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return ESP_ERR_INVALID_SIZE;
    }

    char *buf = alloc_asset_mem((size_t)sz + 1U);
    if (buf == NULL) {
        fclose(f);
        return ESP_ERR_NO_MEM;
    }

    size_t read_n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[read_n] = '\0';
    *out_json = buf;
    if (out_len != NULL) {
        *out_len = read_n;
    }
    return ESP_OK;
}

esp_err_t ob_storage_save_config_json(const char *json, size_t len)
{
    if (json == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *tmp_path = "/fs/config.json.tmp";
    FILE *f = fopen(tmp_path, "wb");
    if (f == NULL) {
        int err_no = errno;
        ESP_LOGE(TAG, "ob_storage_save_config_json: fopen(%s) failed: errno=%d (%s)",
                 tmp_path, err_no, strerror(err_no));
        return ESP_FAIL;
    }
    size_t written = fwrite(json, 1, len, f);
    int write_errno = errno;
    fclose(f);
    if (written != len) {
        ESP_LOGE(TAG, "ob_storage_save_config_json: fwrite(%s) wrote %zu/%zu bytes: errno=%d (%s)",
                 tmp_path, written, len, write_errno, strerror(write_errno));
        remove(tmp_path);
        return ESP_FAIL;
    }
    if (rename(tmp_path, OB_FS_CONFIG_PATH) != 0) {
        int ren_errno = errno;
        ESP_LOGE(TAG, "ob_storage_save_config_json: rename(%s -> %s) failed: errno=%d (%s)",
                 tmp_path, OB_FS_CONFIG_PATH, ren_errno, strerror(ren_errno));
        remove(tmp_path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t ob_storage_clear_config(void)
{
    remove("/fs/config.json.tmp");
    if (remove(OB_FS_CONFIG_PATH) == 0 || errno == ENOENT) {
        ESP_LOGW(TAG, "Removed %s", OB_FS_CONFIG_PATH);
        return ESP_OK;
    }
    ESP_LOGW(TAG, "Failed removing %s: errno=%d", OB_FS_CONFIG_PATH, errno);
    return ESP_FAIL;
}

esp_err_t ob_storage_parse_obic_header(
    const uint8_t *hdr,
    size_t payload_len,
    char out_id[33],
    uint16_t *out_w,
    uint16_t *out_h,
    uint8_t *out_fmt,
    lv_color_format_t *out_lv_cf,
    uint32_t *out_stride,
    size_t *out_px_bytes)
{
    if (hdr == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (memcmp(hdr, OB_OBIC_MAGIC, 4) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    char local_id[33];
    memcpy(local_id, hdr + 4, 32);
    local_id[32] = '\0';
    if (!is_safe_asset_id(local_id)) {
        return ESP_ERR_INVALID_ARG;
    }

    uint16_t w = (uint16_t)(hdr[36] | ((uint16_t)hdr[37] << 8));
    uint16_t h = (uint16_t)(hdr[38] | ((uint16_t)hdr[39] << 8));
    uint8_t fmt = hdr[40];
    if (w == 0 || h == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t px_a8 = (size_t)w * (size_t)h;
    size_t px_rgb565 = px_a8 * 2U;
    size_t px_rgb565a8 = px_a8 * 3U;

    size_t px_bytes = 0;
    lv_color_format_t lv_cf = LV_COLOR_FORMAT_A8;
    uint32_t stride = w;

    if (fmt == OB_OBIC_FMT_A8) {
        px_bytes = px_a8;
        lv_cf = LV_COLOR_FORMAT_A8;
        stride = w;
    } else if (fmt == OB_OBIC_FMT_RGB565) {
        if (payload_len == px_rgb565a8) {
            /* Backward compatibility with legacy v1.1 RGB565A8 cached icons. */
            px_bytes = px_rgb565a8;
            lv_cf = LV_COLOR_FORMAT_RGB565A8;
            stride = (uint32_t)(w * 2U);
        } else {
            /* v1.2 full-color byte-swapped RGB565 (e.g. 120x120 media_cover_active). */
            px_bytes = px_rgb565;
            lv_cf = LV_COLOR_FORMAT_RGB565_SWAPPED;
            stride = (uint32_t)(w * 2U);
        }
    } else if (fmt == OB_OBIC_FMT_RGB565A8) {
        px_bytes = px_rgb565a8;
        lv_cf = LV_COLOR_FORMAT_RGB565A8;
        stride = (uint32_t)(w * 2U);
    } else {
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (payload_len != 0 && payload_len != px_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (out_id != NULL) {
        memcpy(out_id, local_id, 33);
    }
    if (out_w != NULL) *out_w = w;
    if (out_h != NULL) *out_h = h;
    if (out_fmt != NULL) *out_fmt = fmt;
    if (out_lv_cf != NULL) *out_lv_cf = lv_cf;
    if (out_stride != NULL) *out_stride = stride;
    if (out_px_bytes != NULL) *out_px_bytes = px_bytes;
    return ESP_OK;
}

static ob_icon_slot_t *load_icon_into_slot_locked(const char *asset_id)
{
    for (size_t i = 0; i < MAX_LOADED_ICONS; i++) {
        if (s_icon_cache[i].in_use && strcmp(s_icon_cache[i].asset_id, asset_id) == 0) {
            return &s_icon_cache[i];
        }
    }

    /* Promote any PSRAM-staged transient asset (e.g. V2 media_cover_active) without flash I/O. */
    for (size_t i = 0; i < MAX_RAM_STAGED_ICONS; i++) {
        if (s_ram_staged[i].in_use && strcmp(s_ram_staged[i].asset_id, asset_id) == 0) {
            for (size_t k = 0; k < MAX_LOADED_ICONS; k++) {
                if (!s_icon_cache[k].in_use) {
                    s_icon_cache[k] = s_ram_staged[i];
                    memset(&s_ram_staged[i], 0, sizeof(s_ram_staged[i]));
                    return &s_icon_cache[k];
                }
            }
            return NULL;
        }
    }

    char path[96];
    snprintf(path, sizeof(path), "%s/%s.bin", OB_FS_ICONS_DIR, asset_id);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }

    fseek(f, 0, SEEK_END);
    long file_sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (file_sz <= OB_OBIC_HDR_LEN) {
        fclose(f);
        return NULL;
    }
    size_t payload_len = (size_t)(file_sz - OB_OBIC_HDR_LEN);

    uint8_t hdr[OB_OBIC_HDR_LEN];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return NULL;
    }

    char parsed_id[33];
    uint16_t w = 0, h = 0;
    uint8_t fmt = 0;
    lv_color_format_t lv_cf = LV_COLOR_FORMAT_A8;
    uint32_t stride = 0;
    size_t px_bytes = 0;
    if (ob_storage_parse_obic_header(hdr, payload_len, parsed_id, &w, &h, &fmt, &lv_cf, &stride, &px_bytes) != ESP_OK) {
        fclose(f);
        return NULL;
    }

    uint8_t *px_buf = alloc_asset_mem(px_bytes);
    if (px_buf == NULL) {
        fclose(f);
        ESP_LOGW(TAG, "OOM loading icon %s (%zu B, largest_free=%zu B, total_free=%zu B)",
                 asset_id, px_bytes,
                 heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                 heap_caps_get_free_size(MALLOC_CAP_8BIT));
        return NULL;
    }

    if (fread(px_buf, 1, px_bytes, f) != px_bytes) {
        free(px_buf);
        fclose(f);
        return NULL;
    }
    fclose(f);

    ob_icon_slot_t *slot = NULL;
    for (size_t i = 0; i < MAX_LOADED_ICONS; i++) {
        if (!s_icon_cache[i].in_use) {
            slot = &s_icon_cache[i];
            break;
        }
    }
    if (slot == NULL) {
        free(px_buf);
        return NULL;
    }

    memset(slot, 0, sizeof(*slot));
    slot->in_use = true;
    snprintf(slot->asset_id, sizeof(slot->asset_id), "%s", parsed_id);
    slot->pixels = px_buf;
    slot->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    slot->dsc.header.cf = lv_cf;
    slot->dsc.header.w = w;
    slot->dsc.header.h = h;
    slot->dsc.header.stride = stride;
    slot->dsc.data_size = (uint32_t)px_bytes;
    slot->dsc.data = px_buf;
    return slot;
}

esp_err_t ob_storage_save_obic_frame(
    const uint8_t *frame,
    size_t frame_len,
    char *out_asset_id,
    size_t out_asset_id_sz)
{
    if (frame == NULL || frame_len <= OB_OBIC_HDR_LEN) {
        return ESP_ERR_INVALID_ARG;
    }

    char asset_id[33];
    uint16_t w = 0, h = 0;
    uint8_t fmt = 0;
    lv_color_format_t lv_cf = LV_COLOR_FORMAT_A8;
    uint32_t stride = 0;
    size_t px_bytes = 0;
    size_t payload_len = frame_len - OB_OBIC_HDR_LEN;
    esp_err_t err = ob_storage_parse_obic_header(frame, payload_len, asset_id, &w, &h, &fmt, &lv_cf, &stride, &px_bytes);
    if (err != ESP_OK || frame_len != (OB_OBIC_HDR_LEN + px_bytes)) {
        return ESP_ERR_INVALID_ARG;
    }

    char path[96];
    char tmp_path[104];
    snprintf(path, sizeof(path), "%s/%s.bin", OB_FS_ICONS_DIR, asset_id);
    snprintf(tmp_path, sizeof(tmp_path), "%s/.%s.tmp", OB_FS_ICONS_DIR, asset_id);

    /* Serialize LittleFS replacement against Core 1 reads; Core 1 handles RAM eviction safely. */
    if (xSemaphoreTake(s_icon_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    FILE *f = fopen(tmp_path, "wb");
    if (f == NULL) {
        xSemaphoreGive(s_icon_mutex);
        return ESP_FAIL;
    }
    size_t written = fwrite(frame, 1, frame_len, f);
    fclose(f);
    if (written != frame_len) {
        remove(tmp_path);
        xSemaphoreGive(s_icon_mutex);
        return ESP_FAIL;
    }
    int ren = rename(tmp_path, path);
    if (ren != 0) {
        remove(tmp_path);
    }
    xSemaphoreGive(s_icon_mutex);
    if (ren != 0) {
        return ESP_FAIL;
    }

    if (out_asset_id != NULL && out_asset_id_sz > 0) {
        snprintf(out_asset_id, out_asset_id_sz, "%s", asset_id);
    }

    ESP_LOGI(TAG, "Cached OBIC asset %s (%ux%u, fmt=0x%02X, cf=0x%02X, %zu B)",
             asset_id, w, h, fmt, (unsigned)lv_cf, px_bytes);
    return ESP_OK;
}

esp_err_t ob_storage_commit_obic_file(
    const char *tmp_path,
    const uint8_t *hdr,
    size_t total_len,
    char *out_asset_id,
    size_t out_asset_id_sz)
{
    if (tmp_path == NULL || hdr == NULL || total_len <= OB_OBIC_HDR_LEN) {
        if (tmp_path != NULL) remove(tmp_path);
        return ESP_ERR_INVALID_ARG;
    }

    char asset_id[33];
    uint16_t w = 0, h = 0;
    uint8_t fmt = 0;
    lv_color_format_t lv_cf = LV_COLOR_FORMAT_A8;
    uint32_t stride = 0;
    size_t px_bytes = 0;
    size_t payload_len = total_len - OB_OBIC_HDR_LEN;
    esp_err_t err = ob_storage_parse_obic_header(hdr, payload_len, asset_id, &w, &h, &fmt, &lv_cf, &stride, &px_bytes);
    if (err != ESP_OK || total_len != (OB_OBIC_HDR_LEN + px_bytes)) {
        remove(tmp_path);
        return ESP_ERR_INVALID_ARG;
    }

    char path[96];
    snprintf(path, sizeof(path), "%s/%s.bin", OB_FS_ICONS_DIR, asset_id);

    if (xSemaphoreTake(s_icon_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        remove(tmp_path);
        return ESP_ERR_TIMEOUT;
    }
    int ren = rename(tmp_path, path);
    if (ren != 0) {
        remove(tmp_path);
    }
    xSemaphoreGive(s_icon_mutex);
    if (ren != 0) {
        return ESP_FAIL;
    }

    if (out_asset_id != NULL && out_asset_id_sz > 0) {
        snprintf(out_asset_id, out_asset_id_sz, "%s", asset_id);
    }

    ESP_LOGI(TAG, "Cached streamed OBIC asset %s (%ux%u, fmt=0x%02X, cf=0x%02X, %zu B)",
             asset_id, w, h, fmt, (unsigned)lv_cf, px_bytes);
    return ESP_OK;
}

esp_err_t ob_storage_stage_ram_icon(
    const uint8_t *frame,
    size_t frame_len,
    char *out_asset_id,
    size_t out_asset_id_sz)
{
    if (frame == NULL || frame_len <= OB_OBIC_HDR_LEN) {
        return ESP_ERR_INVALID_ARG;
    }

    char asset_id[33];
    uint16_t w = 0, h = 0;
    uint8_t fmt = 0;
    lv_color_format_t lv_cf = LV_COLOR_FORMAT_A8;
    uint32_t stride = 0;
    size_t px_bytes = 0;
    size_t payload_len = frame_len - OB_OBIC_HDR_LEN;
    esp_err_t err = ob_storage_parse_obic_header(frame, payload_len, asset_id, &w, &h, &fmt, &lv_cf, &stride, &px_bytes);
    if (err != ESP_OK || frame_len != (OB_OBIC_HDR_LEN + px_bytes)) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t *px_buf = alloc_asset_mem(px_bytes);
    if (px_buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(px_buf, frame + OB_OBIC_HDR_LEN, px_bytes);

    if (xSemaphoreTake(s_icon_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        free(px_buf);
        return ESP_ERR_TIMEOUT;
    }

    ob_icon_slot_t *slot = NULL;
    for (size_t i = 0; i < MAX_RAM_STAGED_ICONS; i++) {
        if (s_ram_staged[i].in_use && strcmp(s_ram_staged[i].asset_id, asset_id) == 0) {
            slot = &s_ram_staged[i];
            break;
        }
    }
    if (slot == NULL) {
        for (size_t i = 0; i < MAX_RAM_STAGED_ICONS; i++) {
            if (!s_ram_staged[i].in_use) {
                slot = &s_ram_staged[i];
                break;
            }
        }
    }
    if (slot == NULL) {
        slot = &s_ram_staged[0];
    }

    if (slot->in_use && slot->pixels != NULL) {
        free(slot->pixels);
    }
    memset(slot, 0, sizeof(*slot));
    slot->in_use = true;
    snprintf(slot->asset_id, sizeof(slot->asset_id), "%s", asset_id);
    slot->pixels = px_buf;
    slot->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    slot->dsc.header.cf = lv_cf;
    slot->dsc.header.w = w;
    slot->dsc.header.h = h;
    slot->dsc.header.stride = stride;
    slot->dsc.data_size = (uint32_t)px_bytes;
    slot->dsc.data = px_buf;
    xSemaphoreGive(s_icon_mutex);

    if (out_asset_id != NULL && out_asset_id_sz > 0) {
        snprintf(out_asset_id, out_asset_id_sz, "%s", asset_id);
    }

    ESP_LOGI(TAG, "Staged OBIC asset %s in PSRAM (%ux%u, fmt=0x%02X, cf=0x%02X, %zu B)",
             asset_id, w, h, fmt, (unsigned)lv_cf, px_bytes);
    return ESP_OK;
}

size_t ob_storage_list_cached_icons(char out_ids[][33], size_t max_count)
{
    DIR *dir = opendir(OB_FS_ICONS_DIR);
    if (dir == NULL) {
        return 0;
    }
    size_t count = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL && count < max_count) {
        const char *name = ent->d_name;
        size_t len = strlen(name);
        if (len > 4 && strcmp(name + len - 4, ".bin") == 0) {
            size_t id_len = len - 4;
            if (id_len > 32) id_len = 32;
            memcpy(out_ids[count], name, id_len);
            out_ids[count][id_len] = '\0';
            count++;
        }
    }
    closedir(dir);
    return count;
}

void ob_storage_preload_all_icons_v2(void)
{
#if CONFIG_SPIRAM
    /* Allocate off-stack so main_task doesn't overflow before intr_alloc / drivers init. */
    char (*ids)[33] = alloc_asset_mem(MAX_LOADED_ICONS * sizeof(*ids));
    if (ids == NULL) {
        ESP_LOGW(TAG, "Failed allocating icon preload list");
        return;
    }
    memset(ids, 0, MAX_LOADED_ICONS * sizeof(*ids));
    size_t count = ob_storage_list_cached_icons(ids, MAX_LOADED_ICONS);
    if (xSemaphoreTake(s_icon_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        for (size_t i = 0; i < count; i++) {
            load_icon_into_slot_locked(ids[i]);
        }
        xSemaphoreGive(s_icon_mutex);
    }
    free(ids);
    ESP_LOGI(TAG, "V2 PSRAM preloaded %zu cached icons", count);
#endif
}

bool ob_storage_stat_icon(
    const char *asset_id,
    uint16_t *out_w,
    uint16_t *out_h,
    lv_color_format_t *out_lv_cf)
{
    if (!is_safe_asset_id(asset_id)) {
        return false;
    }
    if (xSemaphoreTake(s_icon_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return false;
    }

    bool valid = false;
    char path[96];
    snprintf(path, sizeof(path), "%s/%s.bin", OB_FS_ICONS_DIR, asset_id);
    FILE *f = fopen(path, "rb");
    if (f != NULL) {
        fseek(f, 0, SEEK_END);
        long file_sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t hdr[OB_OBIC_HDR_LEN];
        if (file_sz > OB_OBIC_HDR_LEN && fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr)) {
            size_t payload_len = (size_t)(file_sz - OB_OBIC_HDR_LEN);
            valid = (ob_storage_parse_obic_header(
                         hdr, payload_len, NULL, out_w, out_h, NULL, out_lv_cf, NULL, NULL) == ESP_OK);
        }
        fclose(f);
    }

    xSemaphoreGive(s_icon_mutex);
    return valid;
}

const lv_image_dsc_t *ob_storage_get_icon(const char *asset_id)
{
    if (!is_safe_asset_id(asset_id)) {
        return NULL;
    }
    const lv_image_dsc_t *res = NULL;
    if (xSemaphoreTake(s_icon_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        ob_icon_slot_t *slot = load_icon_into_slot_locked(asset_id);
        if (slot != NULL) {
            res = &slot->dsc;
        }
        xSemaphoreGive(s_icon_mutex);
    }
    return res;
}

void ob_storage_invalidate_icon_cache(const char *asset_id)
{
    if (!is_safe_asset_id(asset_id)) {
        return;
    }
    if (xSemaphoreTake(s_icon_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        for (size_t i = 0; i < MAX_LOADED_ICONS; i++) {
            if (s_icon_cache[i].in_use && strcmp(s_icon_cache[i].asset_id, asset_id) == 0) {
                free(s_icon_cache[i].pixels);
                memset(&s_icon_cache[i], 0, sizeof(s_icon_cache[i]));
                break;
            }
        }
        xSemaphoreGive(s_icon_mutex);
    }
}

void ob_storage_prune_icons_v1(const char *const *keep_ids, size_t keep_count)
{
#if !CONFIG_SPIRAM
    if (xSemaphoreTake(s_icon_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        for (size_t i = 0; i < MAX_LOADED_ICONS; i++) {
            if (!s_icon_cache[i].in_use) {
                continue;
            }
            bool keep = false;
            for (size_t k = 0; k < keep_count; k++) {
                if (keep_ids[k] != NULL && strcmp(s_icon_cache[i].asset_id, keep_ids[k]) == 0) {
                    keep = true;
                    break;
                }
            }
            if (!keep) {
                free(s_icon_cache[i].pixels);
                memset(&s_icon_cache[i], 0, sizeof(s_icon_cache[i]));
            }
        }
        xSemaphoreGive(s_icon_mutex);
    }
#else
    (void)keep_ids;
    (void)keep_count;
#endif
}
