#include "ob_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "display_spi.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "lvgl_private.h"
#include "ob_config.h"
#include "ob_fonts.h"
#include "ob_storage.h"
#include "ws2812.h"

static const char *TAG = "ob_ui";

#define UI_QUEUE_LEN                  32
#define MAX_TRACKED_WIDGETS           48
#define MAX_BARS_DISPLAYS             (3 * 2)
#define MAX_PENDING_INVALID_ICONS     32
#define CONFIG_PUSH_DOT_SIZE          6
#define CONFIG_PUSH_DOT_DURATION_MS   3000
#define CONFIG_PUSH_DOT_RX_TIMEOUT_MS 12000
#define ICON_BATCH_COALESCE_MS        350

typedef enum {
    UI_MSG_RELOAD_CONFIG = 0,
    UI_MSG_SYNC_RECEIVING,
    UI_MSG_PATCH,
    UI_MSG_PAGE_SWITCH,
    UI_MSG_LINK_STATUS,
    UI_MSG_ICON_READY,
    UI_MSG_SHOW_TEST_TEXT,
    UI_MSG_OTA_STATUS,
    UI_MSG_INFO_MODAL,
} ui_msg_type_t;

typedef struct {
    ui_msg_type_t type;
    union {
        cJSON *patch_root;
        struct {
            char page_id[32];
            int delta;
            bool wake;
        } page;
        bool link_connected;
        char asset_id[33];
        char test_text[64];
        struct {
            bool active;
            uint8_t pct;
            char text[48];
        } ota;
        struct {
            bool show;
            char title[36];
            char *body;
        } info;
    } data;
} ui_msg_t;

typedef struct {
    uint8_t slot_idx;
    ob_btn_side_t side;
} disp_tag_t;

typedef struct {
    bool in_use;
    bool is_global;
    char id[32];
    char type[20];
    char fmt[24];
    lv_obj_t *root;
    lv_obj_t *primary;
    lv_obj_t *secondary;
    lv_obj_t *tertiary;
    lv_obj_t *quaternary;
    lv_obj_t *icon;
    lv_obj_t *state_icon_lbl;
    lv_obj_t *cover_box;
    lv_obj_t *cover_img;
    lv_obj_t *cover_placeholder;
    lv_obj_t *aux_container;
    int bar_h;
    int bar_w;
    int bar_gap;
    int bar_min_h;
    lv_color_t icon_color;
    bool show_cover;
    bool player_off;
    uint16_t cover_size;
    char cover_asset_id[33];
    char state_icons[7][33]; /* playing, paused, idle, off, on, standby, buffering */
} tracked_widget_t;

typedef struct {
    lv_obj_t *screen;
    lv_obj_t *icon;
    lv_obj_t *txt_col;
    lv_obj_t *label;
    lv_obj_t *sub;
    lv_color_t icon_color;
    bool has_icon_color;
    const lv_image_dsc_t *icon_dsc;
    uint8_t layout_mode; /* 0=unset, 1=icon_only, 2=icon_text, 3=text_only */
    lv_color_t bg_color;
    bool has_bg_color;
} bar_ui_t;

static QueueHandle_t s_ui_queue = NULL;
static ob_mcp_topology_t s_topology;
static lv_display_t *s_main_disp = NULL;
static disp_tag_t s_main_tag = {.slot_idx = 0, .side = OB_BTN_SIDE_LEFT};
static lv_display_t *s_bar_disps[MAX_BARS_DISPLAYS] = {NULL};
static disp_tag_t s_bar_tags[MAX_BARS_DISPLAYS];
static bar_ui_t s_bar_ui[MAX_BARS_DISPLAYS];

static lv_obj_t *s_page_screen = NULL;
static lv_obj_t *s_test_screen = NULL;
static lv_obj_t *s_splash_status_lbl = NULL;
static lv_obj_t *s_ota_overlay = NULL;
static lv_obj_t *s_ota_status_lbl = NULL;
static lv_obj_t *s_ota_bar_fill = NULL;
static lv_obj_t *s_info_overlay = NULL;
static lv_obj_t *s_info_title_lbl = NULL;
static lv_obj_t *s_info_body_lbl = NULL;
static lv_obj_t *s_config_push_dot = NULL;
static int64_t s_config_push_dot_hide_ms = 0;
static bool s_config_push_dot_is_receiving = false;
static char s_pending_invalid_icons[MAX_PENDING_INVALID_ICONS][33];
static size_t s_pending_invalid_count = 0;
static tracked_widget_t s_widgets[MAX_TRACKED_WIDGETS];
static volatile int s_active_page_idx = 0;
static bool s_link_connected = false;
static bool s_boot_provisioned = false;
static char s_boot_mac_colon[18] = "00:00:00:00:00:00";
static char s_boot_mac_compact[13] = "000000000000";
static volatile uint32_t s_flush_count = 0;

#define OBIC_STREAM_STRIP_LINES 8

typedef struct {
    lv_fs_file_t f;
    uint16_t w;
    uint16_t h;
    uint8_t bpp_bytes;
    lv_draw_buf_t *strip;
    int32_t strip_alloc_w;
    int32_t strip_alloc_h;
} obic_dec_ctx_t;

static lv_fs_drv_t s_ob_fs_drv;

static void *ob_lvfs_open_cb(lv_fs_drv_t *drv, const char *path, lv_fs_mode_t mode)
{
    (void)drv;
    if (path == NULL || (mode & LV_FS_MODE_WR) != 0) {
        return NULL;
    }
    return fopen(path, "rb");
}

static lv_fs_res_t ob_lvfs_close_cb(lv_fs_drv_t *drv, void *file_p)
{
    (void)drv;
    if (file_p == NULL) return LV_FS_RES_INV_PARAM;
    fclose((FILE *)file_p);
    return LV_FS_RES_OK;
}

static lv_fs_res_t ob_lvfs_read_cb(lv_fs_drv_t *drv, void *file_p, void *buf, uint32_t btr, uint32_t *br)
{
    (void)drv;
    if (file_p == NULL || buf == NULL) return LV_FS_RES_INV_PARAM;
    FILE *fp = (FILE *)file_p;
    size_t n = fread(buf, 1, (size_t)btr, fp);
    if (br != NULL) {
        *br = (uint32_t)n;
    }
    return ferror(fp) ? LV_FS_RES_FS_ERR : LV_FS_RES_OK;
}

static lv_fs_res_t ob_lvfs_seek_cb(lv_fs_drv_t *drv, void *file_p, uint32_t pos, lv_fs_whence_t whence)
{
    (void)drv;
    if (file_p == NULL) return LV_FS_RES_INV_PARAM;
    int origin = SEEK_SET;
    if (whence == LV_FS_SEEK_CUR) origin = SEEK_CUR;
    else if (whence == LV_FS_SEEK_END) origin = SEEK_END;
    return (fseek((FILE *)file_p, (long)pos, origin) == 0) ? LV_FS_RES_OK : LV_FS_RES_FS_ERR;
}

static lv_fs_res_t ob_lvfs_tell_cb(lv_fs_drv_t *drv, void *file_p, uint32_t *pos_p)
{
    (void)drv;
    if (file_p == NULL || pos_p == NULL) return LV_FS_RES_INV_PARAM;
    long pos = ftell((FILE *)file_p);
    if (pos < 0) return LV_FS_RES_FS_ERR;
    *pos_p = (uint32_t)pos;
    return LV_FS_RES_OK;
}

static lv_result_t obic_read_file_header(
    lv_fs_file_t *f,
    uint16_t *out_w,
    uint16_t *out_h,
    lv_color_format_t *out_cf,
    uint32_t *out_stride,
    uint8_t *out_bpp)
{
    uint32_t file_sz = 0;
    if (lv_fs_seek(f, 0, LV_FS_SEEK_END) != LV_FS_RES_OK ||
        lv_fs_tell(f, &file_sz) != LV_FS_RES_OK ||
        file_sz <= OB_OBIC_HDR_LEN ||
        lv_fs_seek(f, 0, LV_FS_SEEK_SET) != LV_FS_RES_OK) {
        return LV_RESULT_INVALID;
    }

    uint8_t hdr[OB_OBIC_HDR_LEN];
    uint32_t rn = 0;
    if (lv_fs_read(f, hdr, OB_OBIC_HDR_LEN, &rn) != LV_FS_RES_OK || rn != OB_OBIC_HDR_LEN) {
        return LV_RESULT_INVALID;
    }

    uint16_t w = 0, h = 0;
    uint8_t fmt = 0;
    lv_color_format_t cf = LV_COLOR_FORMAT_A8;
    uint32_t stride = 0;
    size_t payload_len = (size_t)(file_sz - OB_OBIC_HDR_LEN);
    if (ob_storage_parse_obic_header(hdr, payload_len, NULL, &w, &h, &fmt, &cf, &stride, NULL) != ESP_OK) {
        return LV_RESULT_INVALID;
    }
    if (cf != LV_COLOR_FORMAT_RGB565_SWAPPED && cf != LV_COLOR_FORMAT_A8) {
        return LV_RESULT_INVALID;
    }

    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    if (out_cf) *out_cf = cf;
    if (out_stride) *out_stride = stride;
    if (out_bpp) *out_bpp = (cf == LV_COLOR_FORMAT_A8) ? 1U : 2U;
    return LV_RESULT_OK;
}

static lv_result_t obic_decoder_info(
    lv_image_decoder_t *decoder,
    lv_image_decoder_dsc_t *dsc,
    lv_image_header_t *header)
{
    (void)decoder;
    if (dsc == NULL || header == NULL || dsc->src_type != LV_IMAGE_SRC_FILE) {
        return LV_RESULT_INVALID;
    }

    uint16_t w = 0, h = 0;
    lv_color_format_t cf = LV_COLOR_FORMAT_A8;
    uint32_t stride = 0;
    if (obic_read_file_header(&dsc->file, &w, &h, &cf, &stride, NULL) != LV_RESULT_OK) {
        return LV_RESULT_INVALID;
    }

    header->magic = LV_IMAGE_HEADER_MAGIC;
    header->cf = cf;
    header->flags = 0;
    header->w = w;
    header->h = h;
    header->stride = (uint16_t)stride;
    return LV_RESULT_OK;
}

static lv_result_t obic_decoder_open(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc)
{
    (void)decoder;
    if (dsc == NULL || dsc->src_type != LV_IMAGE_SRC_FILE || dsc->src == NULL) {
        return LV_RESULT_INVALID;
    }

    lv_fs_file_t f;
    if (lv_fs_open(&f, (const char *)dsc->src, LV_FS_MODE_RD) != LV_FS_RES_OK) {
        return LV_RESULT_INVALID;
    }

    uint16_t w = 0, h = 0;
    uint8_t bpp = 0;
    if (obic_read_file_header(&f, &w, &h, NULL, NULL, &bpp) != LV_RESULT_OK) {
        lv_fs_close(&f);
        return LV_RESULT_INVALID;
    }

    obic_dec_ctx_t *ctx = lv_malloc_zeroed(sizeof(obic_dec_ctx_t));
    if (ctx == NULL) {
        lv_fs_close(&f);
        return LV_RESULT_INVALID;
    }
    ctx->f = f;
    ctx->w = w;
    ctx->h = h;
    ctx->bpp_bytes = bpp;
    dsc->user_data = ctx;
    dsc->decoded = NULL; /* Stream strip-by-strip via get_area_cb to avoid a 28.8 KB SRAM buffer on V1. */
    return LV_RESULT_OK;
}

static lv_result_t obic_decoder_get_area(
    lv_image_decoder_t *decoder,
    lv_image_decoder_dsc_t *dsc,
    const lv_area_t *full_area,
    lv_area_t *decoded_area)
{
    (void)decoder;
    obic_dec_ctx_t *ctx = (obic_dec_ctx_t *)dsc->user_data;
    if (ctx == NULL || full_area == NULL || decoded_area == NULL) {
        return LV_RESULT_INVALID;
    }

    if (decoded_area->y1 == LV_COORD_MIN) {
        decoded_area->x1 = full_area->x1;
        decoded_area->x2 = full_area->x2;
        decoded_area->y1 = full_area->y1;
    } else {
        decoded_area->y1 = decoded_area->y2 + 1;
    }

    if (decoded_area->y1 > full_area->y2) {
        return LV_RESULT_INVALID;
    }

    int32_t rem = full_area->y2 - decoded_area->y1 + 1;
    int32_t h_px = (rem > OBIC_STREAM_STRIP_LINES) ? OBIC_STREAM_STRIP_LINES : rem;
    decoded_area->y2 = decoded_area->y1 + h_px - 1;

    int32_t w_px = lv_area_get_width(decoded_area);
    if (w_px <= 0 || h_px <= 0) {
        return LV_RESULT_INVALID;
    }

    if (ctx->strip == NULL || ctx->strip_alloc_w != w_px || h_px > ctx->strip_alloc_h) {
        if (ctx->strip != NULL) {
            lv_draw_buf_destroy(ctx->strip);
            ctx->strip = NULL;
        }
        int32_t full_h = lv_area_get_height(full_area);
        int32_t alloc_h = (full_h > OBIC_STREAM_STRIP_LINES) ? OBIC_STREAM_STRIP_LINES : full_h;
        ctx->strip = lv_draw_buf_create((uint32_t)w_px, (uint32_t)alloc_h, dsc->header.cf, LV_STRIDE_AUTO);
        if (ctx->strip == NULL) {
            return LV_RESULT_INVALID;
        }
        ctx->strip_alloc_w = w_px;
        ctx->strip_alloc_h = alloc_h;
    }

    lv_draw_buf_t *strip = lv_draw_buf_reshape(
        ctx->strip, dsc->header.cf, (uint32_t)w_px, (uint32_t)h_px, LV_STRIDE_AUTO);
    if (strip == NULL) {
        return LV_RESULT_INVALID;
    }
    ctx->strip = strip;

    uint32_t row_bytes = (uint32_t)w_px * (uint32_t)ctx->bpp_bytes;
    uint32_t dst_stride = strip->header.stride;
    if (decoded_area->x1 == 0 && w_px == (int32_t)ctx->w && dst_stride == row_bytes) {
        uint32_t offset = (uint32_t)OB_OBIC_HDR_LEN +
                          (uint32_t)decoded_area->y1 * (uint32_t)ctx->w * (uint32_t)ctx->bpp_bytes;
        uint32_t need = row_bytes * (uint32_t)h_px;
        uint32_t got = 0;
        if (lv_fs_seek(&ctx->f, offset, LV_FS_SEEK_SET) != LV_FS_RES_OK ||
            lv_fs_read(&ctx->f, strip->data, need, &got) != LV_FS_RES_OK ||
            got != need) {
            return LV_RESULT_INVALID;
        }
    } else {
        for (int32_t r = 0; r < h_px; r++) {
            uint32_t offset = (uint32_t)OB_OBIC_HDR_LEN +
                              ((uint32_t)(decoded_area->y1 + r) * (uint32_t)ctx->w + (uint32_t)decoded_area->x1) *
                                  (uint32_t)ctx->bpp_bytes;
            uint32_t got = 0;
            uint8_t *dst_row = strip->data + (uint32_t)r * dst_stride;
            if (lv_fs_seek(&ctx->f, offset, LV_FS_SEEK_SET) != LV_FS_RES_OK ||
                lv_fs_read(&ctx->f, dst_row, row_bytes, &got) != LV_FS_RES_OK ||
                got != row_bytes) {
                return LV_RESULT_INVALID;
            }
        }
    }

    dsc->decoded = strip;
    return LV_RESULT_OK;
}

static void obic_decoder_close(lv_image_decoder_t *decoder, lv_image_decoder_dsc_t *dsc)
{
    (void)decoder;
    obic_dec_ctx_t *ctx = (obic_dec_ctx_t *)dsc->user_data;
    if (ctx != NULL) {
        if (ctx->strip != NULL) {
            lv_draw_buf_destroy(ctx->strip);
            ctx->strip = NULL;
        }
        lv_fs_close(&ctx->f);
        lv_free(ctx);
        dsc->user_data = NULL;
    }
    dsc->decoded = NULL;
}

static void register_ob_fs_and_decoder(void)
{
    lv_fs_drv_init(&s_ob_fs_drv);
    s_ob_fs_drv.letter = 'O';
    s_ob_fs_drv.open_cb = ob_lvfs_open_cb;
    s_ob_fs_drv.close_cb = ob_lvfs_close_cb;
    s_ob_fs_drv.read_cb = ob_lvfs_read_cb;
    s_ob_fs_drv.seek_cb = ob_lvfs_seek_cb;
    s_ob_fs_drv.tell_cb = ob_lvfs_tell_cb;
    lv_fs_drv_register(&s_ob_fs_drv);

    lv_image_decoder_t *dec = lv_image_decoder_create();
    if (dec != NULL) {
        lv_image_decoder_set_info_cb(dec, obic_decoder_info);
        lv_image_decoder_set_open_cb(dec, obic_decoder_open);
        lv_image_decoder_set_get_area_cb(dec, obic_decoder_get_area);
        lv_image_decoder_set_close_cb(dec, obic_decoder_close);
        dec->name = "OBIC";
    }
}

static inline bool ob_color_eq(lv_color_t a, lv_color_t b)
{
    return a.red == b.red && a.green == b.green && a.blue == b.blue;
}

static void set_label_text_if_changed(lv_obj_t *lbl, const char *text)
{
    if (lbl == NULL) {
        return;
    }
    const char *next = (text != NULL) ? text : "";
    const char *cur = lv_label_get_text(lbl);
    if (cur == NULL || strcmp(cur, next) != 0) {
        lv_label_set_text(lbl, next);
    }
}

static void common_flush_wait_cb(lv_display_t *disp)
{
    (void)disp;
    display_spi_flush_wait();
}

static void common_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    s_flush_count++;
    const disp_tag_t *tag = (const disp_tag_t *)lv_display_get_user_data(disp);
    if (tag == NULL) {
        lv_display_flush_ready(disp);
        return;
    }
    uint32_t w = (uint32_t)(area->x2 - area->x1 + 1);
    uint32_t h = (uint32_t)(area->y2 - area->y1 + 1);
    lv_draw_sw_rgb565_swap(px_map, w * h);

    if (lv_display_is_double_buffered(disp) && !lv_display_flush_is_last(disp)) {
        esp_err_t err = display_spi_flush_async(
            tag->slot_idx,
            tag->side,
            (uint16_t)area->x1,
            (uint16_t)area->y1,
            (uint16_t)area->x2,
            (uint16_t)area->y2,
            (const uint16_t *)px_map
        );
        if (err != ESP_OK) {
            lv_display_flush_ready(disp);
        }
        return;
    }

    display_spi_flush(
        tag->slot_idx,
        tag->side,
        (uint16_t)area->x1,
        (uint16_t)area->y1,
        (uint16_t)area->x2,
        (uint16_t)area->y2,
        (const uint16_t *)px_map
    );
    lv_display_flush_ready(disp);
}

static void lv_tick_cb(void *arg)
{
    (void)arg;
    lv_tick_inc(5);
}

static void apply_align(lv_obj_t *obj, const cJSON *w)
{
    const cJSON *align_item = cJSON_GetObjectItemCaseSensitive(w, "align");
    const char *align_str = cJSON_IsString(align_item) ? align_item->valuestring : "top_left";
    int x = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "x"))
                ? cJSON_GetObjectItemCaseSensitive(w, "x")->valueint
                : 0;
    int y = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "y"))
                ? cJSON_GetObjectItemCaseSensitive(w, "y")->valueint
                : 0;

    if (strcmp(align_str, "top_mid") == 0) {
        lv_obj_align(obj, LV_ALIGN_TOP_MID, x, y);
    } else if (strcmp(align_str, "top_right") == 0) {
        lv_obj_align(obj, LV_ALIGN_TOP_RIGHT, -x, y);
    } else if (strcmp(align_str, "center") == 0) {
        lv_obj_align(obj, LV_ALIGN_CENTER, x, y);
    } else if (strcmp(align_str, "bottom_left") == 0) {
        lv_obj_align(obj, LV_ALIGN_BOTTOM_LEFT, x, -y);
    } else if (strcmp(align_str, "bottom_mid") == 0) {
        lv_obj_align(obj, LV_ALIGN_BOTTOM_MID, x, -y);
    } else if (strcmp(align_str, "bottom_right") == 0) {
        lv_obj_align(obj, LV_ALIGN_BOTTOM_RIGHT, -x, -y);
    } else {
        lv_obj_align(obj, LV_ALIGN_TOP_LEFT, x, y);
    }
}

static lv_color_t json_color(const cJSON *obj, const char *key, lv_color_t fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    lv_color_t out = fallback;
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        ob_config_parse_hex_color(item->valuestring, &out, NULL);
    }
    return out;
}

static const lv_font_t *json_resolve_font(
    const cJSON *obj,
    const char *family_key,
    const char *size_key,
    const char *fallback_family,
    int fallback_sz)
{
    const char *family = fallback_family;
    int size = fallback_sz;

    if (cJSON_IsObject(obj)) {
        const cJSON *f = cJSON_GetObjectItemCaseSensitive(obj, family_key);
        if (cJSON_IsString(f) && f->valuestring != NULL && f->valuestring[0] != '\0') {
            family = f->valuestring;
        } else if (cJSON_IsNumber(f)) {
            /* Backward compatibility with v1.1 integer "font": 20 schema */
            size = f->valueint;
        }

        const cJSON *s = cJSON_GetObjectItemCaseSensitive(obj, size_key);
        if (cJSON_IsNumber(s)) {
            size = s->valueint;
        } else if (strcmp(size_key, "size") == 0) {
            const cJSON *fs = cJSON_GetObjectItemCaseSensitive(obj, "font_size");
            if (cJSON_IsNumber(fs)) {
                size = fs->valueint;
            }
        }
    }

    return ob_font_resolve(family, size);
}

static const lv_font_t *json_font(const cJSON *obj, int fallback_sz)
{
    return json_resolve_font(obj, "font", "size", "montserrat", fallback_sz);
}

static void apply_image_recolor_for_dsc(lv_obj_t *img, const lv_image_dsc_t *dsc, lv_color_t col)
{
    if (dsc != NULL && dsc->header.cf == LV_COLOR_FORMAT_A8) {
        lv_obj_set_style_image_recolor(img, col, 0);
        lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    } else {
        lv_obj_set_style_image_recolor_opa(img, LV_OPA_TRANSP, 0);
    }
}

static void apply_text_field_style(
    lv_obj_t *lbl,
    const cJSON *style_obj,
    const cJSON *fallback_obj,
    const char *def_family,
    int def_size,
    lv_color_t def_color)
{
    const cJSON *src = cJSON_IsObject(style_obj) ? style_obj : fallback_obj;
    const lv_font_t *font = json_resolve_font(src, "font", "size", def_family, def_size);
    lv_color_t color = json_color(src, "color", def_color);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, color, 0);
}

static void apply_text_field_style_patch(
    lv_obj_t *lbl,
    const cJSON *style_obj,
    const char *def_family,
    int def_size,
    lv_color_t def_color)
{
    if (!cJSON_IsObject(style_obj)) {
        return;
    }
    if (cJSON_HasObjectItem(style_obj, "font") ||
        cJSON_HasObjectItem(style_obj, "size") ||
        cJSON_HasObjectItem(style_obj, "font_size")) {
        const lv_font_t *font = json_resolve_font(style_obj, "font", "size", def_family, def_size);
        lv_obj_set_style_text_font(lbl, font, 0);
    }
    if (cJSON_HasObjectItem(style_obj, "color")) {
        lv_color_t color = json_color(style_obj, "color", def_color);
        lv_obj_set_style_text_color(lbl, color, 0);
    }
}

static int media_state_index(const char *state)
{
    if (state == NULL || state[0] == '\0') return -1;
    if (strcasecmp(state, "playing") == 0) return 0;
    if (strcasecmp(state, "paused") == 0) return 1;
    if (strcasecmp(state, "idle") == 0) return 2;
    if (strcasecmp(state, "off") == 0 ||
        strcasecmp(state, "unavailable") == 0) return 3;
    if (strcasecmp(state, "on") == 0) return 4;
    if (strcasecmp(state, "standby") == 0) return 5;
    if (strcasecmp(state, "buffering") == 0) return 6;
    return -1;
}

static const char *media_state_symbol(const char *state)
{
    switch (media_state_index(state)) {
    case 0: return LV_SYMBOL_PLAY;
    case 1: return LV_SYMBOL_PAUSE;
    case 2: return LV_SYMBOL_STOP;
    case 3:
    case 4:
    case 5: return LV_SYMBOL_POWER;
    case 6: return LV_SYMBOL_REFRESH;
    default: return LV_SYMBOL_AUDIO;
    }
}

static const char *media_state_display_text(const char *state)
{
    if (state == NULL || state[0] == '\0') return "Idle";
    switch (media_state_index(state)) {
    case 0: return "Playing";
    case 1: return "Paused";
    case 2: return "Idle";
    case 3: return "Off";
    case 4: return "On";
    case 5: return "Standby";
    case 6: return "Buffering";
    default: return state;
    }
}

static void update_media_player_cover(tracked_widget_t *tw)
{
    if (tw == NULL || tw->cover_box == NULL) {
        return;
    }
    if (!tw->show_cover) {
        lv_obj_set_hidden(tw->cover_box, true);
        return;
    }
    lv_obj_set_hidden(tw->cover_box, false);

#if CONFIG_SPIRAM
    const lv_image_dsc_t *dsc = NULL;
    if (!tw->player_off && tw->cover_asset_id[0] != '\0') {
        dsc = ob_storage_get_icon(tw->cover_asset_id);
    }

    if (dsc != NULL && tw->cover_img != NULL) {
        lv_image_set_src(tw->cover_img, dsc);
        apply_image_recolor_for_dsc(tw->cover_img, dsc, tw->icon_color);
        lv_obj_set_hidden(tw->cover_img, false);
        if (tw->cover_placeholder != NULL) {
            lv_obj_set_hidden(tw->cover_placeholder, true);
        }
    } else {
        if (tw->cover_img != NULL) {
            lv_image_set_src(tw->cover_img, NULL);
            lv_obj_set_hidden(tw->cover_img, true);
        }
        if (tw->cover_placeholder != NULL) {
            lv_obj_set_style_text_color(tw->cover_placeholder, tw->icon_color, 0);
            lv_obj_set_hidden(tw->cover_placeholder, false);
        }
    }
#else
    bool have_cover = false;
    lv_color_format_t cover_cf = LV_COLOR_FORMAT_RGB565_SWAPPED;
    if (!tw->player_off && tw->cover_asset_id[0] != '\0') {
        have_cover = ob_storage_stat_icon(tw->cover_asset_id, NULL, NULL, &cover_cf);
    }

    if (have_cover && tw->cover_img != NULL) {
        char cover_src[64];
        snprintf(cover_src, sizeof(cover_src), "O:%s/%s.bin", OB_FS_ICONS_DIR, tw->cover_asset_id);
        lv_image_cache_drop(cover_src);
        lv_image_set_src(tw->cover_img, cover_src);
        if (cover_cf == LV_COLOR_FORMAT_A8) {
            lv_obj_set_style_image_recolor(tw->cover_img, tw->icon_color, 0);
            lv_obj_set_style_image_recolor_opa(tw->cover_img, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_image_recolor_opa(tw->cover_img, LV_OPA_TRANSP, 0);
        }
        lv_obj_set_hidden(tw->cover_img, false);
        if (tw->cover_placeholder != NULL) {
            lv_obj_set_hidden(tw->cover_placeholder, true);
        }
    } else {
        if (tw->cover_img != NULL) {
            lv_image_set_src(tw->cover_img, NULL);
            lv_obj_set_hidden(tw->cover_img, true);
        }
        if (tw->cover_placeholder != NULL) {
            lv_obj_set_style_text_color(tw->cover_placeholder, tw->icon_color, 0);
            lv_obj_set_hidden(tw->cover_placeholder, false);
        }
    }
#endif
}

static void update_media_player_state(
    tracked_widget_t *tw,
    const char *state_str,
    const char *override_icon_id)
{
    if (tw == NULL) return;
    int idx = media_state_index(state_str);
    if (state_str != NULL) {
        tw->player_off = (idx == 3);
    }

    const char *obic_id = NULL;
    if (override_icon_id != NULL && override_icon_id[0] != '\0') {
        obic_id = override_icon_id;
    } else if (idx >= 0 && idx < 7 && tw->state_icons[idx][0] != '\0') {
        obic_id = tw->state_icons[idx];
    }

    const lv_image_dsc_t *dsc = (obic_id != NULL) ? ob_storage_get_icon(obic_id) : NULL;
    if (dsc != NULL && tw->icon != NULL) {
        lv_image_set_src(tw->icon, dsc);
        apply_image_recolor_for_dsc(tw->icon, dsc, tw->icon_color);
        lv_obj_set_hidden(tw->icon, false);
        if (tw->state_icon_lbl != NULL) {
            lv_obj_set_hidden(tw->state_icon_lbl, true);
        }
    } else {
        if (tw->icon != NULL) {
            lv_image_set_src(tw->icon, NULL);
            lv_obj_set_hidden(tw->icon, true);
        }
        if (tw->state_icon_lbl != NULL) {
            if (state_str != NULL) {
                lv_label_set_text(tw->state_icon_lbl, media_state_symbol(state_str));
            }
            lv_obj_set_style_text_color(tw->state_icon_lbl, tw->icon_color, 0);
            lv_obj_set_hidden(tw->state_icon_lbl, false);
        }
    }

    if (state_str != NULL && tw->quaternary != NULL) {
        lv_label_set_text(tw->quaternary, media_state_display_text(state_str));
    }

    update_media_player_cover(tw);
}

static const char *extract_text_field(const cJSON *field, const cJSON **out_style_obj)
{
    if (cJSON_IsString(field) && field->valuestring != NULL) {
        if (out_style_obj != NULL) *out_style_obj = NULL;
        return field->valuestring;
    }
    if (cJSON_IsObject(field)) {
        if (out_style_obj != NULL) *out_style_obj = field;
        const cJSON *txt = cJSON_GetObjectItemCaseSensitive(field, "text");
        if (cJSON_IsString(txt) && txt->valuestring != NULL) {
            return txt->valuestring;
        }
    }
    if (out_style_obj != NULL) *out_style_obj = NULL;
    return "";
}

static tracked_widget_t *alloc_tracked(bool is_global, const char *id, const char *type)
{
    for (size_t i = 0; i < MAX_TRACKED_WIDGETS; i++) {
        if (!s_widgets[i].in_use) {
            memset(&s_widgets[i], 0, sizeof(s_widgets[i]));
            s_widgets[i].in_use = true;
            s_widgets[i].is_global = is_global;
            snprintf(s_widgets[i].id, sizeof(s_widgets[i].id), "%s", id ? id : "");
            snprintf(s_widgets[i].type, sizeof(s_widgets[i].type), "%s", type ? type : "");
            return &s_widgets[i];
        }
    }
    return NULL;
}

static tracked_widget_t *find_tracked(bool is_global, const char *id)
{
    if (id == NULL) return NULL;
    for (size_t i = 0; i < MAX_TRACKED_WIDGETS; i++) {
        if (s_widgets[i].in_use && s_widgets[i].is_global == is_global &&
            strcmp(s_widgets[i].id, id) == 0) {
            return &s_widgets[i];
        }
    }
    return NULL;
}

static void sync_bar_graph_axis_layout(tracked_widget_t *tw)
{
    if (tw == NULL || tw->root == NULL) return;
    lv_obj_t *wrap = lv_obj_get_child(tw->root, 0);
    lv_obj_t *xrow = lv_obj_get_child(tw->root, 1);
    if (wrap == NULL || xrow == NULL) return;

    lv_obj_update_layout(wrap);
    int32_t x_pad = 0;
    if (tw->aux_container != NULL && lv_obj_get_child_count(wrap) >= 2) {
        lv_obj_t *ycol = lv_obj_get_child(wrap, 0);
        if (ycol != NULL && ycol != tw->aux_container) {
            x_pad = lv_obj_get_width(ycol) + 2;
        }
    }
    lv_obj_set_style_pad_left(xrow, x_pad, 0);
}

static void apply_bar_graph_axis_style(
    tracked_widget_t *tw,
    const cJSON *src,
    bool apply_font,
    bool apply_color)
{
    if (tw == NULL) return;
    lv_obj_t *lbls[4] = {tw->primary, tw->secondary, tw->tertiary, tw->quaternary};
    const lv_font_t *axis_font = apply_font ? json_font(src, 14) : NULL;
    lv_color_t axis_col = apply_color ? json_color(src, "color", lv_color_hex(0x94A3B8)) : lv_color_hex(0x94A3B8);

    for (size_t i = 0; i < 4; i++) {
        if (lbls[i] == NULL) continue;
        if (apply_font) {
            lv_obj_set_style_text_font(lbls[i], axis_font, 0);
        }
        if (apply_color) {
            lv_obj_set_style_text_color(lbls[i], axis_col, 0);
        }
    }
}

static void render_bar_graph_bars(tracked_widget_t *tw, const cJSON *w)
{
    if (tw->aux_container == NULL) return;
    lv_obj_clean(tw->aux_container);

    int h = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "h"))
                ? cJSON_GetObjectItemCaseSensitive(w, "h")->valueint
                : (tw->bar_h > 0 ? tw->bar_h : 60);
    int bar_w = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "bar_w"))
                    ? cJSON_GetObjectItemCaseSensitive(w, "bar_w")->valueint
                    : (tw->bar_w > 0 ? tw->bar_w : 3);
    int gap = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "gap"))
                  ? cJSON_GetObjectItemCaseSensitive(w, "gap")->valueint
                  : (tw->bar_gap >= 0 ? tw->bar_gap : 1);
    int min_bar_h = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "min_bar_h"))
                        ? cJSON_GetObjectItemCaseSensitive(w, "min_bar_h")->valueint
                        : (tw->bar_min_h > 0 ? tw->bar_min_h : 2);

    const cJSON *y_labels = cJSON_GetObjectItemCaseSensitive(w, "y_labels");
    if (cJSON_IsArray(y_labels) && cJSON_GetArraySize(y_labels) >= 2) {
        const cJSON *y0 = cJSON_GetArrayItem(y_labels, 0);
        const cJSON *y1 = cJSON_GetArrayItem(y_labels, 1);
        if (tw->primary != NULL && cJSON_IsString(y0) && y0->valuestring != NULL) {
            lv_label_set_text(tw->primary, y0->valuestring);
        }
        if (tw->secondary != NULL && cJSON_IsString(y1) && y1->valuestring != NULL) {
            lv_label_set_text(tw->secondary, y1->valuestring);
        }
    }

    const cJSON *x_labels = cJSON_GetObjectItemCaseSensitive(w, "x_labels");
    if (cJSON_IsArray(x_labels) && cJSON_GetArraySize(x_labels) >= 1) {
        const cJSON *x0 = cJSON_GetArrayItem(x_labels, 0);
        if (tw->tertiary != NULL && cJSON_IsString(x0) && x0->valuestring != NULL) {
            lv_label_set_text(tw->tertiary, x0->valuestring);
        }
        if (cJSON_GetArraySize(x_labels) >= 2) {
            const cJSON *x1 = cJSON_GetArrayItem(x_labels, 1);
            if (tw->quaternary != NULL && cJSON_IsString(x1) && x1->valuestring != NULL) {
                lv_label_set_text(tw->quaternary, x1->valuestring);
            }
        }
    }

    bool has_font = cJSON_HasObjectItem(w, "font") || cJSON_HasObjectItem(w, "size") || cJSON_HasObjectItem(w, "font_size");
    bool has_color = cJSON_HasObjectItem(w, "color");
    if (has_font || has_color) {
        apply_bar_graph_axis_style(tw, w, has_font, has_color);
    }
    if (cJSON_IsArray(y_labels) || has_font) {
        sync_bar_graph_axis_layout(tw);
    }

    const cJSON *min_j = cJSON_GetObjectItemCaseSensitive(w, "min");
    const cJSON *max_j = cJSON_GetObjectItemCaseSensitive(w, "max");
    double min_v = cJSON_IsNumber(min_j) ? min_j->valuedouble : 0.0;
    double max_v = cJSON_IsNumber(max_j) ? max_j->valuedouble : 1.0;
    double span = (max_v - min_v > 0.0001) ? (max_v - min_v) : 1.0;

    lv_obj_set_style_pad_column(tw->aux_container, gap, 0);

    const cJSON *bars = cJSON_GetObjectItemCaseSensitive(w, "bars");
    int count = cJSON_IsArray(bars) ? cJSON_GetArraySize(bars) : 0;
    for (int i = 0; i < count; i++) {
        const cJSON *b = cJSON_GetArrayItem(bars, i);
        const cJSON *val_j = cJSON_GetObjectItemCaseSensitive(b, "v");
        double val = cJSON_IsNumber(val_j) ? val_j->valuedouble : min_v;
        double norm = (val - min_v) / span;
        if (norm < 0.0) norm = 0.0;
        if (norm > 1.0) norm = 1.0;

        int bh = (int)(norm * (double)(h - 4) + 0.5);
        if (bh < min_bar_h) bh = min_bar_h;

        lv_obj_t *bar = lv_obj_create(tw->aux_container);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, bar_w, bh);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(bar, json_color(b, "c", lv_color_hex(0x22C55E)), 0);
    }
}

static void free_line_pts_cb(lv_event_t *e)
{
    void *pts = lv_event_get_user_data(e);
    free(pts);
}

static void render_canvas_ops(tracked_widget_t *tw, const cJSON *w)
{
    if (tw->root == NULL) return;
    lv_obj_clean(tw->root);

    const cJSON *draw = cJSON_GetObjectItemCaseSensitive(w, "draw");
    int count = cJSON_IsArray(draw) ? cJSON_GetArraySize(draw) : 0;
    for (int i = 0; i < count; i++) {
        const cJSON *op_obj = cJSON_GetArrayItem(draw, i);
        const cJSON *op_j = cJSON_GetObjectItemCaseSensitive(op_obj, "op");
        const char *op = cJSON_IsString(op_j) ? op_j->valuestring : "";
        int x = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(op_obj, "x"))
                    ? cJSON_GetObjectItemCaseSensitive(op_obj, "x")->valueint : 0;
        int y = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(op_obj, "y"))
                    ? cJSON_GetObjectItemCaseSensitive(op_obj, "y")->valueint : 0;
        lv_color_t col = json_color(op_obj, "c", lv_color_white());

        if (strcmp(op, "rect") == 0 || strcmp(op, "fill_rect") == 0) {
            int rw = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(op_obj, "w"))
                         ? cJSON_GetObjectItemCaseSensitive(op_obj, "w")->valueint : 8;
            int rh = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(op_obj, "h"))
                         ? cJSON_GetObjectItemCaseSensitive(op_obj, "h")->valueint : 8;
            lv_obj_t *r = lv_obj_create(tw->root);
            lv_obj_remove_style_all(r);
            lv_obj_set_pos(r, x, y);
            lv_obj_set_size(r, rw, rh);
            if (strcmp(op, "fill_rect") == 0) {
                lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
                lv_obj_set_style_bg_color(r, col, 0);
            } else {
                lv_obj_set_style_border_width(r, 1, 0);
                lv_obj_set_style_border_color(r, col, 0);
            }
        } else if (strcmp(op, "line") == 0) {
            int x2 = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(op_obj, "x2"))
                         ? cJSON_GetObjectItemCaseSensitive(op_obj, "x2")->valueint : (x + 10);
            int y2 = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(op_obj, "y2"))
                         ? cJSON_GetObjectItemCaseSensitive(op_obj, "y2")->valueint : y;
            int lw = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(op_obj, "w"))
                         ? cJSON_GetObjectItemCaseSensitive(op_obj, "w")->valueint : 1;
            if (lw < 1) lw = 1;
            lv_point_precise_t *pts = malloc(sizeof(lv_point_precise_t) * 2U);
            if (pts != NULL) {
                pts[0].x = (lv_value_precise_t)x;
                pts[0].y = (lv_value_precise_t)y;
                pts[1].x = (lv_value_precise_t)x2;
                pts[1].y = (lv_value_precise_t)y2;
                lv_obj_t *ln = lv_line_create(tw->root);
                lv_line_set_points(ln, pts, 2);
                lv_obj_set_style_line_color(ln, col, 0);
                lv_obj_set_style_line_width(ln, lw, 0);
                lv_obj_set_style_line_rounded(ln, false, 0);
                lv_obj_add_event_cb(ln, free_line_pts_cb, LV_EVENT_DELETE, pts);
            }
        } else if (strcmp(op, "text") == 0) {
            const cJSON *txt_j = cJSON_GetObjectItemCaseSensitive(op_obj, "text");
            lv_obj_t *lbl = lv_label_create(tw->root);
            lv_obj_set_pos(lbl, x, y);
            lv_obj_set_style_text_font(lbl, json_font(op_obj, 12), 0);
            lv_obj_set_style_text_color(lbl, col, 0);
            lv_label_set_text(lbl, cJSON_IsString(txt_j) ? txt_j->valuestring : "");
        }
    }
}

static void create_widget_on_parent(lv_obj_t *parent, bool is_global, const cJSON *w, int page_count)
{
    const cJSON *id_j = cJSON_GetObjectItemCaseSensitive(w, "id");
    const cJSON *type_j = cJSON_GetObjectItemCaseSensitive(w, "type");
    if (!cJSON_IsString(id_j) || !cJSON_IsString(type_j)) return;

    const char *id = id_j->valuestring;
    const char *type = type_j->valuestring;
    tracked_widget_t *tw = alloc_tracked(is_global, id, type);
    if (tw == NULL) return;

    if (strcmp(type, "clock") == 0) {
        const cJSON *fmt_j = cJSON_GetObjectItemCaseSensitive(w, "fmt");
        snprintf(tw->fmt, sizeof(tw->fmt), "%s",
                 (cJSON_IsString(fmt_j) && fmt_j->valuestring) ? fmt_j->valuestring : "%H:%M");
        lv_obj_t *lbl = lv_label_create(parent);
        lv_obj_set_style_text_font(lbl, json_font(w, 20), 0);
        lv_obj_set_style_text_color(lbl, json_color(w, "color", lv_color_white()), 0);
        time_t now = time(NULL);
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        char tbuf[32];
        strftime(tbuf, sizeof(tbuf), tw->fmt, &tm_now);
        lv_label_set_text(lbl, tbuf);
        apply_align(lbl, w);
        tw->root = lbl;
        tw->primary = lbl;
    } else if (strcmp(type, "label") == 0) {
        const cJSON *txt_style = NULL;
        const char *txt = extract_text_field(cJSON_GetObjectItemCaseSensitive(w, "text"), &txt_style);
        lv_obj_t *lbl = lv_label_create(parent);
        apply_text_field_style(lbl, txt_style, w, "montserrat", 16, lv_color_hex(0xFFC800));
        lv_label_set_text(lbl, txt);
        apply_align(lbl, w);
        tw->root = lbl;
        tw->primary = lbl;
    } else if (strcmp(type, "divider") == 0) {
        int dw = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "w"))
                     ? cJSON_GetObjectItemCaseSensitive(w, "w")->valueint : 296;
        lv_obj_t *div = lv_obj_create(parent);
        lv_obj_remove_style_all(div);
        lv_obj_set_size(div, dw, 1);
        lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(div, json_color(w, "color", lv_color_hex(0x334155)), 0);
        apply_align(div, w);
        tw->root = div;
    } else if (strcmp(type, "status_dot") == 0) {
        lv_obj_t *dot = lv_obj_create(parent);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 8, 8);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(
            dot, s_link_connected ? lv_color_hex(0x22C55E) : lv_color_hex(0xEF4444), 0);
        apply_align(dot, w);
        tw->root = dot;
        tw->primary = dot;
    } else if (strcmp(type, "page_dots") == 0) {
        lv_obj_t *row = lv_obj_create(parent);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(row, 5, 0);
        lv_color_t active_col = json_color(w, "active_color", lv_color_hex(0x38BDF8));
        int count = (page_count > 0) ? page_count : 1;
        for (int i = 0; i < count; i++) {
            lv_obj_t *d = lv_obj_create(row);
            lv_obj_remove_style_all(d);
            lv_obj_set_size(d, 6, 6);
            lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(
                d, (i == s_active_page_idx) ? active_col : lv_color_hex(0x475569), 0);
        }
        apply_align(row, w);
        tw->root = row;
    } else if (strcmp(type, "page_name") == 0) {
        char page_name[48] = {0};
        ob_config_get_page_name_locked(s_active_page_idx, page_name, sizeof(page_name));
        lv_obj_t *lbl = lv_label_create(parent);
        apply_text_field_style(lbl, NULL, w, "montserrat", 16, lv_color_white());
        lv_label_set_text(lbl, page_name[0] ? page_name : "HomeButton");
        apply_align(lbl, w);
        tw->root = lbl;
        tw->primary = lbl;
    } else if (strcmp(type, "icon") == 0) {
        const cJSON *ic_j = cJSON_GetObjectItemCaseSensitive(w, "icon");
        const lv_image_dsc_t *dsc = cJSON_IsString(ic_j) ? ob_storage_get_icon(ic_j->valuestring) : NULL;
        tw->icon_color = json_color(w, "icon_color", lv_color_white());
        lv_obj_t *img = lv_image_create(parent);
        if (dsc != NULL) {
            lv_image_set_src(img, dsc);
            apply_image_recolor_for_dsc(img, dsc, tw->icon_color);
        }
        apply_align(img, w);
        tw->root = img;
        tw->icon = img;
    } else if (strcmp(type, "stat_block") == 0 || strcmp(type, "icon_stat") == 0) {
        lv_obj_t *box = lv_obj_create(parent);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(box, 6, 0);

        if (strcmp(type, "icon_stat") == 0) {
            const cJSON *ic_j = cJSON_GetObjectItemCaseSensitive(w, "icon");
            const lv_image_dsc_t *dsc = cJSON_IsString(ic_j) ? ob_storage_get_icon(ic_j->valuestring) : NULL;
            tw->icon_color = json_color(w, "icon_color", lv_color_white());
            lv_obj_t *img = lv_image_create(box);
            if (dsc != NULL) {
                lv_image_set_src(img, dsc);
                apply_image_recolor_for_dsc(img, dsc, tw->icon_color);
            }
            tw->icon = img;
        }

        const cJSON *align_j = cJSON_GetObjectItemCaseSensitive(w, "align");
        const char *align_s = cJSON_IsString(align_j) ? align_j->valuestring : "top_left";
        bool is_right_align = (strcmp(align_s, "top_right") == 0 || strcmp(align_s, "bottom_right") == 0);
        lv_flex_align_t cross_align = is_right_align ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START;

        lv_obj_t *col = lv_obj_create(box);
        lv_obj_remove_style_all(col);
        lv_obj_set_size(col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, cross_align, cross_align);

        const cJSON *lbl_style = NULL;
        const char *lbl_txt = extract_text_field(cJSON_GetObjectItemCaseSensitive(w, "label"), &lbl_style);
        lv_obj_t *lbl = lv_label_create(col);
        apply_text_field_style(lbl, lbl_style, w, "montserrat", 16, lv_color_hex(0xFFC800));
        lv_obj_set_style_text_align(lbl, is_right_align ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_text(lbl, lbl_txt);

        int gap = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "gap"))
                      ? cJSON_GetObjectItemCaseSensitive(w, "gap")->valueint : 0;
        const lv_font_t *lbl_font = lv_obj_get_style_text_font(lbl, 0);
        int32_t lbl_desc = (lbl_font != NULL) ? (int32_t)lbl_font->base_line : 4;
        lv_obj_set_style_pad_row(col, gap - lbl_desc, 0);

        lv_obj_t *val_row = lv_obj_create(col);
        lv_obj_remove_style_all(val_row);
        lv_obj_set_size(val_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(val_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(val_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        lv_obj_set_style_pad_column(val_row, 3, 0);

        const cJSON *val_style = NULL;
        const char *val_txt = extract_text_field(cJSON_GetObjectItemCaseSensitive(w, "value"), &val_style);
        lv_obj_t *val = lv_label_create(val_row);
        apply_text_field_style(val, val_style, w, "montserrat", 28, lv_color_white());
        lv_obj_set_style_text_align(val, is_right_align ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_text(val, val_txt);

        const cJSON *unit_style = NULL;
        const char *unit_txt = extract_text_field(cJSON_GetObjectItemCaseSensitive(w, "unit"), &unit_style);
        lv_obj_t *unit = lv_label_create(val_row);
        apply_text_field_style(unit, unit_style, w, "montserrat", 16, lv_color_hex(0xA6A6A6));
        lv_label_set_text(unit, unit_txt);
        lv_obj_set_hidden(unit, unit_txt[0] == '\0');

        const lv_font_t *val_font = lv_obj_get_style_text_font(val, 0);
        const lv_font_t *unit_font = lv_obj_get_style_text_font(unit, 0);
        if (val_font != NULL && unit_font != NULL && val_font->base_line > unit_font->base_line) {
            lv_obj_set_style_margin_bottom(unit, (int32_t)(val_font->base_line - unit_font->base_line), 0);
        }

        apply_align(box, w);
        lv_obj_update_layout(box);
        tw->root = box;
        tw->primary = val;
        tw->secondary = lbl;
        tw->tertiary = unit;
    } else if (strcmp(type, "media_player") == 0) {
        int wx = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "x"))
                     ? cJSON_GetObjectItemCaseSensitive(w, "x")->valueint : 0;
        int avail_w = OB_MAIN_WIDTH - wx - 8;
        if (avail_w < 160) avail_w = OB_MAIN_WIDTH;
        int mp_w = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "w"))
                       ? cJSON_GetObjectItemCaseSensitive(w, "w")->valueint : avail_w;

        const cJSON *sc_j = cJSON_GetObjectItemCaseSensitive(w, "show_cover");
        tw->show_cover = !cJSON_IsFalse(sc_j);
        int csz = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "cover_size"))
                      ? cJSON_GetObjectItemCaseSensitive(w, "cover_size")->valueint : 120;
        if (csz < 32) csz = 32;
        if (csz > 160) csz = 160;
        tw->cover_size = (uint16_t)csz;
        tw->icon_color = json_color(w, "icon_color", lv_color_hex(0xFFC800));

        const cJSON *cid_j = cJSON_GetObjectItemCaseSensitive(w, "cover_asset_id");
        if (cid_j == NULL) {
            cid_j = cJSON_GetObjectItemCaseSensitive(w, "cover_asset");
        }
        if (cid_j == NULL) {
            snprintf(tw->cover_asset_id, sizeof(tw->cover_asset_id), "%s", "media_cover_active");
        } else if (cJSON_IsString(cid_j) && cid_j->valuestring != NULL) {
            snprintf(tw->cover_asset_id, sizeof(tw->cover_asset_id), "%s", cid_j->valuestring);
        } else {
            tw->cover_asset_id[0] = '\0';
        }

        const cJSON *si_obj = cJSON_GetObjectItemCaseSensitive(w, "state_icons");
        if (cJSON_IsObject(si_obj)) {
            static const char *const k_states[7] = {
                "playing", "paused", "idle", "off", "on", "standby", "buffering"
            };
            for (int k = 0; k < 7; k++) {
                const cJSON *si = cJSON_GetObjectItemCaseSensitive(si_obj, k_states[k]);
                if (cJSON_IsString(si) && si->valuestring != NULL) {
                    snprintf(tw->state_icons[k], sizeof(tw->state_icons[k]), "%s", si->valuestring);
                }
            }
        }

        const cJSON *tf_j = cJSON_GetObjectItemCaseSensitive(w, "text_font");
        const char *text_family = (cJSON_IsString(tf_j) && tf_j->valuestring && tf_j->valuestring[0])
                                      ? tf_j->valuestring
                                      : "montserrat";
        int text_size = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "text_size"))
                            ? cJSON_GetObjectItemCaseSensitive(w, "text_size")->valueint : 18;
        lv_color_t text_color = json_color(w, "text_color", lv_color_white());

        lv_obj_t *box = lv_obj_create(parent);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, mp_w, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(box, 10, 0);

        /* Left: 120x120 RGB565 OBIC album art frame with fallback symbol */
        lv_obj_t *cover_box = lv_obj_create(box);
        lv_obj_remove_style_all(cover_box);
        lv_obj_set_size(cover_box, csz, csz);
        lv_obj_set_style_radius(cover_box, 6, 0);
        lv_obj_set_style_clip_corner(cover_box, true, 0);
        lv_obj_set_style_bg_opa(cover_box, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(cover_box, lv_color_hex(0x1E293B), 0);

        lv_obj_t *cover_ph = lv_label_create(cover_box);
        lv_obj_set_style_text_font(cover_ph, ob_font_symbol_for_size(28), 0);
        lv_obj_set_style_text_color(cover_ph, tw->icon_color, 0);
        lv_label_set_text(cover_ph, LV_SYMBOL_AUDIO);
        lv_obj_center(cover_ph);

        lv_obj_t *cover_img = lv_image_create(cover_box);
        lv_obj_set_size(cover_img, csz, csz);
        lv_obj_center(cover_img);
        lv_obj_set_hidden(cover_img, true);

        tw->cover_box = cover_box;
        tw->cover_img = cover_img;
        tw->cover_placeholder = cover_ph;

        /* Right: State row + Title / Artist / Album lines */
        lv_obj_t *info_col = lv_obj_create(box);
        lv_obj_remove_style_all(info_col);
        lv_obj_set_size(info_col, 0, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(info_col, 1);
        lv_obj_set_flex_flow(info_col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(info_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(info_col, 4, 0);

        const cJSON *ss_j = cJSON_GetObjectItemCaseSensitive(w, "show_state");
        bool show_state = !cJSON_IsFalse(ss_j);
        const char *st_txt = "";
        if (show_state) {
            lv_obj_t *state_row = lv_obj_create(info_col);
            lv_obj_remove_style_all(state_row);
            lv_obj_set_size(state_row, LV_PCT(100), LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(state_row, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(state_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_column(state_row, 6, 0);

            lv_obj_t *st_img = lv_image_create(state_row);
            lv_obj_set_hidden(st_img, true);
            tw->icon = st_img;

            lv_obj_t *st_sym = lv_label_create(state_row);
            lv_obj_set_style_text_font(st_sym, ob_font_symbol_for_size(16), 0);
            lv_obj_set_style_text_color(st_sym, tw->icon_color, 0);
            tw->state_icon_lbl = st_sym;

            const cJSON *st_style = NULL;
            st_txt = extract_text_field(cJSON_GetObjectItemCaseSensitive(w, "state"), &st_style);
            lv_obj_t *st_lbl = lv_label_create(state_row);
            apply_text_field_style(
                st_lbl, st_style, NULL, "montserrat", 14,
                json_color(w, "state_color", tw->icon_color));
            lv_label_set_long_mode(st_lbl, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_flex_grow(st_lbl, 1);
            tw->quaternary = st_lbl;
        } else {
            const cJSON *st_style = NULL;
            st_txt = extract_text_field(cJSON_GetObjectItemCaseSensitive(w, "state"), &st_style);
        }

        const cJSON *title_style = NULL;
        const cJSON *title_item = cJSON_GetObjectItemCaseSensitive(w, "title");
        if (title_item == NULL) {
            title_item = cJSON_GetObjectItemCaseSensitive(w, "media_title");
        }
        const char *title_txt = extract_text_field(title_item, &title_style);
        lv_obj_t *title_row = lv_obj_create(info_col);
        lv_obj_remove_style_all(title_row);
        lv_obj_set_size(title_row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(title_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(title_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(title_row, 5, 0);
        const lv_image_dsc_t *title_dsc = ob_storage_get_icon("mdi_music_note_20");
        if (title_dsc != NULL) {
            lv_obj_t *ti = lv_image_create(title_row);
            lv_image_set_src(ti, title_dsc);
            apply_image_recolor_for_dsc(ti, title_dsc, tw->icon_color);
        }
        lv_obj_t *title_lbl = lv_label_create(title_row);
        apply_text_field_style(title_lbl, title_style, NULL, text_family, text_size, text_color);
        lv_label_set_long_mode(title_lbl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_flex_grow(title_lbl, 1);
        lv_obj_set_height(title_lbl, lv_font_get_line_height(lv_obj_get_style_text_font(title_lbl, 0)));
        lv_label_set_text(title_lbl, title_txt);
        tw->primary = title_lbl;

        const cJSON *artist_style = NULL;
        const cJSON *artist_item = cJSON_GetObjectItemCaseSensitive(w, "artist");
        if (artist_item == NULL) {
            artist_item = cJSON_GetObjectItemCaseSensitive(w, "media_artist");
        }
        const char *artist_txt = extract_text_field(artist_item, &artist_style);
        lv_obj_t *artist_row = lv_obj_create(info_col);
        lv_obj_remove_style_all(artist_row);
        lv_obj_set_size(artist_row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(artist_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(artist_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(artist_row, 5, 0);
        const lv_image_dsc_t *artist_dsc = ob_storage_get_icon("mdi_account_music_20");
        if (artist_dsc != NULL) {
            lv_obj_t *ai = lv_image_create(artist_row);
            lv_image_set_src(ai, artist_dsc);
            apply_image_recolor_for_dsc(ai, artist_dsc, tw->icon_color);
        }
        lv_obj_t *artist_lbl = lv_label_create(artist_row);
        apply_text_field_style(
            artist_lbl, artist_style, NULL, text_family,
            cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "artist_size"))
                ? cJSON_GetObjectItemCaseSensitive(w, "artist_size")->valueint
                : text_size,
            json_color(w, "artist_color", text_color));
        lv_label_set_long_mode(artist_lbl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_flex_grow(artist_lbl, 1);
        lv_obj_set_height(artist_lbl, lv_font_get_line_height(lv_obj_get_style_text_font(artist_lbl, 0)));
        lv_label_set_text(artist_lbl, artist_txt);
        lv_obj_set_hidden(artist_row, artist_txt[0] == '\0');
        tw->secondary = artist_lbl;

        const cJSON *album_style = NULL;
        const cJSON *album_item = cJSON_GetObjectItemCaseSensitive(w, "album");
        if (album_item == NULL) {
            album_item = cJSON_GetObjectItemCaseSensitive(w, "media_album_name");
        }
        const char *album_txt = extract_text_field(album_item, &album_style);
        lv_obj_t *album_row = lv_obj_create(info_col);
        lv_obj_remove_style_all(album_row);
        lv_obj_set_size(album_row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(album_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(album_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(album_row, 5, 0);
        const lv_image_dsc_t *album_dsc = ob_storage_get_icon("mdi_music_box_20");
        if (album_dsc != NULL) {
            lv_obj_t *ali = lv_image_create(album_row);
            lv_image_set_src(ali, album_dsc);
            apply_image_recolor_for_dsc(ali, album_dsc, tw->icon_color);
        }
        lv_obj_t *album_lbl = lv_label_create(album_row);
        apply_text_field_style(
            album_lbl, album_style, NULL, text_family,
            cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "album_size"))
                ? cJSON_GetObjectItemCaseSensitive(w, "album_size")->valueint
                : text_size,
            json_color(w, "album_color", text_color));
        lv_label_set_long_mode(album_lbl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_flex_grow(album_lbl, 1);
        lv_obj_set_height(album_lbl, lv_font_get_line_height(lv_obj_get_style_text_font(album_lbl, 0)));
        lv_label_set_text(album_lbl, album_txt);
        lv_obj_set_hidden(album_row, album_txt[0] == '\0');
        tw->tertiary = album_lbl;

        const cJSON *init_icon = cJSON_GetObjectItemCaseSensitive(w, "icon");
        if (init_icon == NULL) {
            init_icon = cJSON_GetObjectItemCaseSensitive(w, "state_icon");
        }
        update_media_player_state(
            tw, st_txt, cJSON_IsString(init_icon) ? init_icon->valuestring : NULL);

        apply_align(box, w);
        lv_obj_update_layout(box);
        tw->root = box;
    } else if (strcmp(type, "bar_graph") == 0) {
        int h = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "h"))
                    ? cJSON_GetObjectItemCaseSensitive(w, "h")->valueint : 60;
        tw->bar_h = h;
        tw->bar_w = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "bar_w"))
                        ? cJSON_GetObjectItemCaseSensitive(w, "bar_w")->valueint : 3;
        tw->bar_gap = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "gap"))
                          ? cJSON_GetObjectItemCaseSensitive(w, "gap")->valueint : 1;
        tw->bar_min_h = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "min_bar_h"))
                            ? cJSON_GetObjectItemCaseSensitive(w, "min_bar_h")->valueint : 2;
        const cJSON *ticks_j = cJSON_GetObjectItemCaseSensitive(w, "show_ticks");
        bool show_ticks = !cJSON_IsFalse(ticks_j);

        const lv_font_t *axis_font = json_font(w, 14);
        lv_color_t axis_color = json_color(w, "color", lv_color_hex(0x94A3B8));

        lv_obj_t *outer = lv_obj_create(parent);
        lv_obj_remove_style_all(outer);
        lv_obj_set_size(outer, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(outer, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(outer, 2, 0);

        lv_obj_t *wrap = lv_obj_create(outer);
        lv_obj_remove_style_all(wrap);
        lv_obj_set_size(wrap, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(wrap, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(wrap, 2, 0);

        const cJSON *y_labels = cJSON_GetObjectItemCaseSensitive(w, "y_labels");
        if (cJSON_IsArray(y_labels) && cJSON_GetArraySize(y_labels) >= 2) {
            lv_obj_t *ycol = lv_obj_create(wrap);
            lv_obj_remove_style_all(ycol);
            lv_obj_set_size(ycol, LV_SIZE_CONTENT, h);
            lv_obj_set_flex_flow(ycol, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(ycol, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);

            for (int yi = 1; yi >= 0; yi--) {
                lv_obj_t *yrow = lv_obj_create(ycol);
                lv_obj_remove_style_all(yrow);
                lv_obj_set_size(yrow, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
                lv_obj_set_flex_flow(yrow, LV_FLEX_FLOW_ROW);
                lv_obj_set_flex_align(yrow, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
                lv_obj_set_style_pad_column(yrow, 2, 0);

                lv_obj_t *ylbl = lv_label_create(yrow);
                lv_obj_set_style_text_font(ylbl, axis_font, 0);
                lv_obj_set_style_text_color(ylbl, axis_color, 0);
                const cJSON *yj = cJSON_GetArrayItem(y_labels, yi);
                lv_label_set_text(ylbl, (cJSON_IsString(yj) && yj->valuestring) ? yj->valuestring : "");
                if (yi == 0) {
                    tw->primary = ylbl;
                } else {
                    tw->secondary = ylbl;
                }

                if (show_ticks) {
                    lv_obj_t *ytick = lv_obj_create(yrow);
                    lv_obj_remove_style_all(ytick);
                    lv_obj_set_size(ytick, 4, 1);
                    lv_obj_set_style_bg_opa(ytick, LV_OPA_COVER, 0);
                    lv_obj_set_style_bg_color(ytick, lv_color_white(), 0);
                }
            }
        }

        lv_obj_t *plot = lv_obj_create(wrap);
        lv_obj_remove_style_all(plot);
        lv_obj_set_size(plot, LV_SIZE_CONTENT, h);
        lv_obj_set_flex_flow(plot, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(plot, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        lv_obj_set_style_border_side(plot, LV_BORDER_SIDE_BOTTOM | LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_width(plot, 1, 0);
        lv_obj_set_style_border_color(plot, lv_color_hex(0x475569), 0);
        lv_obj_set_style_pad_left(plot, 2, 0);
        lv_obj_set_style_pad_bottom(plot, 1, 0);

        tw->root = outer;
        tw->aux_container = plot;
        render_bar_graph_bars(tw, w);

        const cJSON *x_labels = cJSON_GetObjectItemCaseSensitive(w, "x_labels");
        if (show_ticks || (cJSON_IsArray(x_labels) && cJSON_GetArraySize(x_labels) >= 1)) {
            lv_obj_t *xrow = lv_obj_create(outer);
            lv_obj_remove_style_all(xrow);
            lv_obj_set_size(xrow, LV_PCT(100), LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(xrow, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(xrow, 1, 0);

            if (show_ticks) {
                lv_obj_t *xtick_row = lv_obj_create(xrow);
                lv_obj_remove_style_all(xtick_row);
                lv_obj_set_size(xtick_row, LV_PCT(100), 4);
                lv_obj_set_flex_flow(xtick_row, LV_FLEX_FLOW_ROW);
                lv_obj_set_flex_align(xtick_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

                for (int ti = 0; ti < 2; ti++) {
                    lv_obj_t *xtick = lv_obj_create(xtick_row);
                    lv_obj_remove_style_all(xtick);
                    lv_obj_set_size(xtick, 1, 4);
                    lv_obj_set_style_bg_opa(xtick, LV_OPA_COVER, 0);
                    lv_obj_set_style_bg_color(xtick, lv_color_white(), 0);
                }
            }

            if (cJSON_IsArray(x_labels) && cJSON_GetArraySize(x_labels) >= 1) {
                lv_obj_t *xlbl_row = lv_obj_create(xrow);
                lv_obj_remove_style_all(xlbl_row);
                lv_obj_set_size(xlbl_row, LV_PCT(100), LV_SIZE_CONTENT);
                lv_obj_set_flex_flow(xlbl_row, LV_FLEX_FLOW_ROW);
                lv_obj_set_flex_align(xlbl_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

                const cJSON *x0 = cJSON_GetArrayItem(x_labels, 0);
                lv_obj_t *x0_lbl = lv_label_create(xlbl_row);
                lv_obj_set_style_text_font(x0_lbl, axis_font, 0);
                lv_obj_set_style_text_color(x0_lbl, axis_color, 0);
                lv_label_set_text(x0_lbl, (cJSON_IsString(x0) && x0->valuestring) ? x0->valuestring : "");
                tw->tertiary = x0_lbl;

                if (cJSON_GetArraySize(x_labels) >= 2) {
                    const cJSON *x1 = cJSON_GetArrayItem(x_labels, 1);
                    lv_obj_t *x1_lbl = lv_label_create(xlbl_row);
                    lv_obj_set_style_text_font(x1_lbl, axis_font, 0);
                    lv_obj_set_style_text_color(x1_lbl, axis_color, 0);
                    lv_label_set_text(x1_lbl, (cJSON_IsString(x1) && x1->valuestring) ? x1->valuestring : "");
                    tw->quaternary = x1_lbl;
                }
            }
            sync_bar_graph_axis_layout(tw);
        }
        apply_align(outer, w);
    } else if (strcmp(type, "arc_gauge") == 0) {
        int min_v = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "min"))
                        ? cJSON_GetObjectItemCaseSensitive(w, "min")->valueint : 0;
        int max_v = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "max"))
                        ? cJSON_GetObjectItemCaseSensitive(w, "max")->valueint : 100;
        lv_obj_t *arc = lv_arc_create(parent);
        lv_obj_set_size(arc, 72, 72);
        lv_arc_set_range(arc, min_v, max_v);
        lv_arc_set_rotation(arc, 135);
        lv_arc_set_bg_angles(arc, 0, 270);
        lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
        lv_obj_set_clickable(arc, false);
        lv_obj_set_style_arc_color(arc, json_color(w, "color", lv_color_hex(0x38BDF8)), LV_PART_INDICATOR);

        const cJSON *val_j = cJSON_GetObjectItemCaseSensitive(w, "value");
        char val_num_buf[24] = {0};
        const char *val_str = extract_text_field(val_j, NULL);
        int val_num = 0;
        if (val_str[0] != '\0') {
            val_num = atoi(val_str);
        } else if (cJSON_IsNumber(val_j)) {
            val_num = val_j->valueint;
            snprintf(val_num_buf, sizeof(val_num_buf), "%g", val_j->valuedouble);
            val_str = val_num_buf;
        }
        lv_arc_set_value(arc, val_num);

        lv_obj_t *lbl = lv_label_create(arc);
        apply_text_field_style(lbl, NULL, w, "montserrat", 14, lv_color_white());
        lv_label_set_text(lbl, val_str[0] ? val_str : "0");
        lv_obj_center(lbl);

        apply_align(arc, w);
        tw->root = arc;
        tw->primary = lbl;
    } else if (strcmp(type, "canvas") == 0) {
        int cw = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "w"))
                     ? cJSON_GetObjectItemCaseSensitive(w, "w")->valueint : 64;
        int ch = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(w, "h"))
                     ? cJSON_GetObjectItemCaseSensitive(w, "h")->valueint : 16;
        lv_obj_t *cv = lv_obj_create(parent);
        lv_obj_remove_style_all(cv);
        lv_obj_set_size(cv, cw, ch);
        apply_align(cv, w);
        tw->root = cv;
        render_canvas_ops(tw, w);
    }
}

static void render_bar_slot(uint8_t bar_ui_idx, const cJSON *slot_cfg, bool is_patch)
{
    if (bar_ui_idx >= MAX_BARS_DISPLAYS || s_bar_disps[bar_ui_idx] == NULL) return;
    bar_ui_t *ui = &s_bar_ui[bar_ui_idx];

    if (slot_cfg == NULL) {
        lv_color_t blk = lv_color_black();
        if (!ui->has_bg_color || !ob_color_eq(ui->bg_color, blk)) {
            lv_obj_set_style_bg_color(ui->screen, blk, 0);
            ui->bg_color = blk;
            ui->has_bg_color = true;
        }
        if (ui->icon_dsc != NULL) {
            lv_image_set_src(ui->icon, NULL);
            ui->icon_dsc = NULL;
        }
        ui->has_icon_color = false;
        ui->layout_mode = 0;
        lv_obj_set_hidden(ui->icon, true);
        set_label_text_if_changed(ui->label, "");
        set_label_text_if_changed(ui->sub, "");
        return;
    }

    if (!is_patch || cJSON_HasObjectItem(slot_cfg, "bg")) {
        lv_color_t bg = json_color(slot_cfg, "bg", lv_color_black());
        if (!is_patch || !ui->has_bg_color || !ob_color_eq(ui->bg_color, bg)) {
            lv_obj_set_style_bg_color(ui->screen, bg, 0);
            ui->bg_color = bg;
            ui->has_bg_color = true;
        }
    }

    if (!is_patch || cJSON_HasObjectItem(slot_cfg, "sub") || cJSON_HasObjectItem(slot_cfg, "sub_font") ||
        cJSON_HasObjectItem(slot_cfg, "sub_size") || cJSON_HasObjectItem(slot_cfg, "sub_color")) {
        const cJSON *sub_j = cJSON_GetObjectItemCaseSensitive(slot_cfg, "sub");
        const cJSON *sub_style = NULL;
        const char *sub_txt = extract_text_field(sub_j, &sub_style);
        if (sub_style != NULL) {
            apply_text_field_style(ui->sub, sub_style, NULL, "montserrat", 18, lv_color_hex(0xFFC800));
        } else if (!is_patch || cJSON_HasObjectItem(slot_cfg, "sub_font") ||
                   cJSON_HasObjectItem(slot_cfg, "sub_size") || cJSON_HasObjectItem(slot_cfg, "sub_color")) {
            const lv_font_t *sf = json_resolve_font(slot_cfg, "sub_font", "sub_size", "montserrat", 18);
            lv_color_t sc = json_color(slot_cfg, "sub_color", lv_color_hex(0xFFC800));
            lv_obj_set_style_text_font(ui->sub, sf, 0);
            lv_obj_set_style_text_color(ui->sub, sc, 0);
        }
        if (!is_patch || sub_j != NULL) {
            set_label_text_if_changed(ui->sub, sub_txt);
        }
    }

    if (!is_patch || cJSON_HasObjectItem(slot_cfg, "label") || cJSON_HasObjectItem(slot_cfg, "label_font") ||
        cJSON_HasObjectItem(slot_cfg, "label_size") || cJSON_HasObjectItem(slot_cfg, "label_color")) {
        const cJSON *lbl_j = cJSON_GetObjectItemCaseSensitive(slot_cfg, "label");
        const cJSON *lbl_style = NULL;
        const char *lbl_txt = extract_text_field(lbl_j, &lbl_style);
        if (lbl_style != NULL) {
            apply_text_field_style(ui->label, lbl_style, slot_cfg, "montserrat", 24, lv_color_white());
        } else if (!is_patch || cJSON_HasObjectItem(slot_cfg, "label_font") ||
                   cJSON_HasObjectItem(slot_cfg, "label_size") || cJSON_HasObjectItem(slot_cfg, "label_color")) {
            const lv_font_t *lf = json_resolve_font(slot_cfg, "label_font", "label_size", "montserrat", 24);
            if (!cJSON_HasObjectItem(slot_cfg, "label_font") && !cJSON_HasObjectItem(slot_cfg, "label_size")) {
                lf = json_resolve_font(slot_cfg, "font", "size", "montserrat", 24);
            }
            lv_color_t lc = json_color(slot_cfg, "label_color", json_color(slot_cfg, "color", lv_color_white()));
            lv_obj_set_style_text_font(ui->label, lf, 0);
            lv_obj_set_style_text_color(ui->label, lc, 0);
        }
        if (!is_patch || lbl_j != NULL) {
            set_label_text_if_changed(ui->label, lbl_txt);
        }
    }

    bool icon_color_changed = false;
    if (cJSON_HasObjectItem(slot_cfg, "icon_color")) {
        lv_color_t next_ic = json_color(slot_cfg, "icon_color", lv_color_white());
        if (!ui->has_icon_color || !ob_color_eq(ui->icon_color, next_ic)) {
            icon_color_changed = true;
        }
        ui->icon_color = next_ic;
        ui->has_icon_color = true;
    } else if (!is_patch) {
        if (ui->has_icon_color) {
            icon_color_changed = true;
        }
        ui->has_icon_color = false;
    }

    const lv_image_dsc_t *prev_dsc = ui->icon_dsc;
    const lv_image_dsc_t *dsc = prev_dsc;
    if (!is_patch || cJSON_HasObjectItem(slot_cfg, "icon")) {
        const cJSON *ic_j = cJSON_GetObjectItemCaseSensitive(slot_cfg, "icon");
        dsc = cJSON_IsString(ic_j) ? ob_storage_get_icon(ic_j->valuestring) : NULL;
        ui->icon_dsc = dsc;
    }
    bool dsc_changed = (!is_patch || dsc != prev_dsc);

    const char *cur_sub = lv_label_get_text(ui->sub);
    const char *cur_lbl = lv_label_get_text(ui->label);
    bool has_text = ((cur_sub != NULL && cur_sub[0] != '\0') || (cur_lbl != NULL && cur_lbl[0] != '\0'));
    uint8_t next_layout = (dsc != NULL) ? (has_text ? 2U : 1U) : 3U;
    bool layout_changed = (!is_patch || next_layout != ui->layout_mode);

    if (next_layout == 1U) {
        if (dsc_changed) {
            lv_image_set_src(ui->icon, dsc);
        }
        if (dsc_changed || icon_color_changed || layout_changed) {
            lv_color_t ic_col = ui->has_icon_color ? ui->icon_color : lv_color_white();
            apply_image_recolor_for_dsc(ui->icon, dsc, ic_col);
        }
        if (layout_changed) {
            lv_obj_set_hidden(ui->icon, false);
            lv_obj_set_hidden(ui->txt_col, true);
            lv_obj_set_flex_align(ui->screen, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_hor(ui->screen, 0, 0);
            lv_obj_set_style_pad_column(ui->screen, 0, 0);
        }
    } else if (next_layout == 2U) {
        if (dsc_changed) {
            lv_image_set_src(ui->icon, dsc);
        }
        if (dsc_changed || icon_color_changed || layout_changed) {
            lv_color_t ic_col = ui->has_icon_color ? ui->icon_color : lv_color_hex(0xFFC800);
            apply_image_recolor_for_dsc(ui->icon, dsc, ic_col);
        }
        if (layout_changed) {
            lv_obj_set_hidden(ui->icon, false);
            lv_obj_set_hidden(ui->txt_col, false);
            lv_obj_set_flex_align(ui->screen, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_hor(ui->screen, 8, 0);
            lv_obj_set_style_pad_column(ui->screen, 8, 0);
            lv_obj_set_size(ui->txt_col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_style_pad_top(ui->txt_col, 0, 0);
            lv_obj_set_style_pad_bottom(ui->txt_col, 0, 0);
            lv_obj_set_flex_align(ui->txt_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
            lv_obj_set_style_text_align(ui->sub, LV_TEXT_ALIGN_LEFT, 0);
            lv_obj_set_style_text_align(ui->label, LV_TEXT_ALIGN_LEFT, 0);
        }
    } else {
        if (dsc_changed) {
            lv_image_set_src(ui->icon, NULL);
            ui->icon_dsc = NULL;
        }
        if (layout_changed) {
            lv_obj_set_hidden(ui->icon, true);
            lv_obj_set_hidden(ui->txt_col, false);
            lv_obj_set_flex_align(ui->screen, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_hor(ui->screen, 0, 0);
            lv_obj_set_style_pad_column(ui->screen, 0, 0);
            lv_obj_set_size(ui->txt_col, OB_BAR_WIDTH - 8, OB_BAR_HEIGHT);
            lv_obj_set_style_pad_top(ui->txt_col, 0, 0);
            lv_obj_set_style_pad_bottom(ui->txt_col, 10, 0);
            lv_obj_set_flex_align(ui->txt_col, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_text_align(ui->sub, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_align(ui->label, LV_TEXT_ALIGN_CENTER, 0);
        }
    }
    ui->layout_mode = next_layout;
}

static void detach_all_lv_images_on_core1(void)
{
    lv_display_set_default(s_main_disp);
    lv_obj_t *top = lv_display_get_layer_top(s_main_disp);
    lv_obj_clean(top);
    lv_obj_clean(s_page_screen);
    s_splash_status_lbl = NULL;
    for (uint8_t i = 0; i < MAX_BARS_DISPLAYS; i++) {
        if (s_bar_ui[i].icon != NULL) {
            lv_image_set_src(s_bar_ui[i].icon, NULL);
        }
        s_bar_ui[i].icon_dsc = NULL;
    }
    memset(s_widgets, 0, sizeof(s_widgets));
}

static void render_onboarding_splash_on_core1(void)
{
    lv_display_set_default(s_main_disp);
    if (s_test_screen != NULL) {
        lv_screen_load(s_page_screen);
        lv_obj_delete(s_test_screen);
        s_test_screen = NULL;
    }
    lv_obj_t *top = lv_display_get_layer_top(s_main_disp);
    if (top != NULL) {
        lv_obj_set_hidden(top, true);
    }

    lv_obj_set_style_bg_color(s_page_screen, lv_color_hex(0x0F172A), 0);

    lv_obj_t *col = lv_obj_create(s_page_screen);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, 296, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 10, 0);
    lv_obj_center(col);

    lv_obj_t *title = lv_label_create(col);
    lv_obj_set_style_text_font(title, ob_font_resolve("montserrat", 24), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x38BDF8), 0);
    lv_label_set_text(title, "HomeButton");

    if (!s_boot_provisioned) {
        lv_obj_t *msg = lv_label_create(col);
        lv_obj_set_width(msg, 288);
        lv_obj_set_style_text_font(msg, ob_font_resolve("montserrat", 16), 0);
        lv_obj_set_style_text_color(msg, lv_color_white(), 0);
        lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(msg, "Welcome to HomeButton,\nprovision via addon");

        lv_obj_t *hint = lv_label_create(col);
        lv_obj_set_width(hint, 288);
        lv_obj_set_style_text_font(hint, ob_font_resolve("montserrat", 14), 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(0x94A3B8), 0);
        lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(hint, "Open HomeButton Studio ->\nUSB Flash & Provision");
    } else {
        lv_obj_t *msg = lv_label_create(col);
        lv_obj_set_width(msg, 288);
        lv_obj_set_style_text_font(msg, ob_font_resolve("montserrat", 14), 0);
        lv_obj_set_style_text_color(msg, lv_color_hex(0xCBD5E1), 0);
        lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(msg, "Register this device in HomeButton Studio:");

        lv_obj_t *mac_lbl = lv_label_create(col);
        lv_obj_set_style_text_font(mac_lbl, ob_font_resolve("montserrat", 18), 0);
        lv_obj_set_style_text_color(mac_lbl, lv_color_hex(0x22C55E), 0);
        lv_label_set_text(mac_lbl, s_boot_mac_colon);

        lv_obj_t *mac_hex = lv_label_create(col);
        lv_obj_set_style_text_font(mac_hex, ob_font_resolve("montserrat", 14), 0);
        lv_obj_set_style_text_color(mac_hex, lv_color_hex(0x94A3B8), 0);
        lv_label_set_text(mac_hex, s_boot_mac_compact);

        s_splash_status_lbl = lv_label_create(col);
        lv_obj_set_style_text_font(s_splash_status_lbl, ob_font_resolve("montserrat", 14), 0);
        lv_obj_set_style_text_color(
            s_splash_status_lbl,
            s_link_connected ? lv_color_hex(0x38BDF8) : lv_color_hex(0xF59E0B),
            0);
        lv_label_set_text(
            s_splash_status_lbl,
            s_link_connected ? "Studio connected — waiting for config" : "Waiting for HomeButton Studio...");
    }

    for (uint8_t bar = 1; bar <= s_topology.bar_count && bar <= 3; bar++) {
        for (uint8_t s = 0; s < 2; s++) {
            uint8_t ui_idx = (uint8_t)((bar - 1U) * 2U + s);
            render_bar_slot(ui_idx, NULL, false);
        }
    }
}

static void render_full_ui_on_core1(void)
{
    int page_count = ob_config_get_page_count();
    if (s_active_page_idx >= page_count) {
        s_active_page_idx = 0;
    }

    /* Detach LVGL image widgets before pruning V1 icon SRAM so no dangling pointers exist. */
    detach_all_lv_images_on_core1();

    if (ob_config_get_rev() <= 0) {
        render_onboarding_splash_on_core1();
        return;
    }

    /* On V1, load only active page + global icons into internal SRAM. */
    char keep_ids[32][33];
    const char *keep_ptrs[32];
    size_t keep_count = ob_config_collect_page_icons(s_active_page_idx, keep_ids, 32);
    for (size_t i = 0; i < keep_count; i++) {
        keep_ptrs[i] = keep_ids[i];
    }
    ob_storage_prune_icons_v1(keep_ptrs, keep_count);

    lv_display_set_default(s_main_disp);
    if (s_test_screen != NULL) {
        lv_screen_load(s_page_screen);
        lv_obj_delete(s_test_screen);
        s_test_screen = NULL;
    }
    lv_obj_t *top = lv_display_get_layer_top(s_main_disp);
    if (top != NULL) {
        lv_obj_set_hidden(top, false);
    }

    if (ob_config_lock()) {
        const cJSON *global = ob_config_get_global_locked();
        const cJSON *g_main = cJSON_GetObjectItemCaseSensitive(global, "main");
        const cJSON *g_widgets = cJSON_GetObjectItemCaseSensitive(g_main, "widgets");
        int gn = cJSON_IsArray(g_widgets) ? cJSON_GetArraySize(g_widgets) : 0;
        for (int i = 0; i < gn; i++) {
            create_widget_on_parent(top, true, cJSON_GetArrayItem(g_widgets, i), page_count);
        }

        const cJSON *page = ob_config_get_page_locked(s_active_page_idx);
        const cJSON *p_main = cJSON_GetObjectItemCaseSensitive(page, "main");
        lv_obj_set_style_bg_color(s_page_screen, lv_color_black(), 0);
        const cJSON *p_widgets = cJSON_GetObjectItemCaseSensitive(p_main, "widgets");
        int pn = cJSON_IsArray(p_widgets) ? cJSON_GetArraySize(p_widgets) : 0;
        for (int i = 0; i < pn; i++) {
            create_widget_on_parent(s_page_screen, false, cJSON_GetArrayItem(p_widgets, i), page_count);
        }

        for (uint8_t bar = 1; bar <= s_topology.bar_count && bar <= 3; bar++) {
            for (uint8_t s = 0; s < 2; s++) {
                char slot_name[16];
                ob_btn_side_t side = (s == 0) ? OB_BTN_SIDE_LEFT : OB_BTN_SIDE_RIGHT;
                ob_config_slot_name(bar, side, slot_name, sizeof(slot_name));
                const cJSON *slot_cfg = ob_config_resolve_bar_locked(s_active_page_idx, slot_name);
                uint8_t ui_idx = (uint8_t)((bar - 1U) * 2U + s);
                render_bar_slot(ui_idx, slot_cfg, false);
            }
        }
        ob_config_unlock();
    }

    ob_brightness_cfg_t bl_cfg;
    ob_config_get_brightness(&bl_cfg);
    display_spi_set_brightness_cfg(&bl_cfg);

    ob_rgb_t leds[OB_WS2812_LED_COUNT];
    ob_config_resolve_leds(s_active_page_idx, leds);
    ws2812_set_all(leds);
}

static void apply_patch_on_core1(const cJSON *patch_root)
{
    const cJSON *payload = cJSON_GetObjectItemCaseSensitive(patch_root, "payload");
    if (!cJSON_IsObject(payload)) {
        payload = patch_root;
    }

    const cJSON *page_j = cJSON_GetObjectItemCaseSensitive(payload, "page");
    const char *page_id = cJSON_IsString(page_j) ? page_j->valuestring : "global";
    bool is_global = (strcmp(page_id, "global") == 0);

    /* Persist both widget and bar patches into the in-memory config tree for all
     * pages (active, inactive, and global) so page switches immediately render
     * the latest sensor values instead of stale ui.config defaults. */
    const cJSON *widgets = cJSON_GetObjectItemCaseSensitive(payload, "widgets");
    if (cJSON_IsObject(widgets)) {
        const cJSON *w_entry = NULL;
        cJSON_ArrayForEach(w_entry, widgets) {
            ob_config_patch_widget(page_id, w_entry->string, w_entry);
        }
    }
    const cJSON *bars = cJSON_GetObjectItemCaseSensitive(payload, "bars");
    if (cJSON_IsObject(bars)) {
        const cJSON *bar_entry = NULL;
        cJSON_ArrayForEach(bar_entry, bars) {
            ob_config_patch_bar_slot(page_id, bar_entry->string, bar_entry);
        }
    }
    if (!is_global && cJSON_IsString(page_j)) {
        char active_id[32];
        if (ob_config_get_page_id(s_active_page_idx, active_id, sizeof(active_id)) &&
            strcmp(active_id, page_j->valuestring) != 0) {
            /* Patch is for a non-active page; RAM config updated above, skip live LVGL update. */
            return;
        }
    }

    if (cJSON_IsObject(widgets)) {
        const cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, widgets) {
            tracked_widget_t *tw = find_tracked(is_global, entry->string);
            if (tw == NULL) continue;
            if (strcmp(tw->type, "stat_block") == 0 || strcmp(tw->type, "icon_stat") == 0) {
                const cJSON *v = cJSON_GetObjectItemCaseSensitive(entry, "value");
                const cJSON *l = cJSON_GetObjectItemCaseSensitive(entry, "label");
                const cJSON *u = cJSON_GetObjectItemCaseSensitive(entry, "unit");
                if (v != NULL && tw->primary != NULL) {
                    const cJSON *vs = NULL;
                    const char *vt = extract_text_field(v, &vs);
                    if (vs != NULL) apply_text_field_style_patch(tw->primary, vs, "montserrat", 28, lv_color_white());
                    set_label_text_if_changed(tw->primary, vt);
                }
                if (l != NULL && tw->secondary != NULL) {
                    const cJSON *ls = NULL;
                    const char *lt = extract_text_field(l, &ls);
                    if (ls != NULL) apply_text_field_style_patch(tw->secondary, ls, "montserrat", 16, lv_color_hex(0xFFC800));
                    set_label_text_if_changed(tw->secondary, lt);
                }
                if (u != NULL && tw->tertiary != NULL) {
                    const cJSON *us = NULL;
                    const char *ut = extract_text_field(u, &us);
                    if (us != NULL) apply_text_field_style_patch(tw->tertiary, us, "montserrat", 16, lv_color_hex(0xA6A6A6));
                    set_label_text_if_changed(tw->tertiary, ut);
                    lv_obj_set_hidden(tw->tertiary, ut[0] == '\0');
                }
                if (strcmp(tw->type, "icon_stat") == 0 && tw->icon != NULL) {
                    const cJSON *ic_j = cJSON_GetObjectItemCaseSensitive(entry, "icon");
                    const cJSON *ic_col = cJSON_GetObjectItemCaseSensitive(entry, "icon_color");
                    if (cJSON_IsString(ic_col) && ic_col->valuestring != NULL) {
                        ob_config_parse_hex_color(ic_col->valuestring, &tw->icon_color, NULL);
                    }
                    if (cJSON_IsString(ic_j) && ic_j->valuestring != NULL) {
                        const lv_image_dsc_t *dsc = ob_storage_get_icon(ic_j->valuestring);
                        if (dsc != NULL) {
                            lv_image_set_src(tw->icon, dsc);
                            apply_image_recolor_for_dsc(tw->icon, dsc, tw->icon_color);
                        }
                    } else if (cJSON_IsString(ic_col)) {
                        lv_obj_set_style_image_recolor(tw->icon, tw->icon_color, 0);
                    }
                }
                if (tw->primary != NULL && tw->tertiary != NULL) {
                    const lv_font_t *vf = lv_obj_get_style_text_font(tw->primary, 0);
                    const lv_font_t *uf = lv_obj_get_style_text_font(tw->tertiary, 0);
                    int32_t mb = (vf != NULL && uf != NULL && vf->base_line > uf->base_line)
                                     ? (int32_t)(vf->base_line - uf->base_line)
                                     : 0;
                    lv_obj_set_style_margin_bottom(tw->tertiary, mb, 0);
                }
                if (tw->root != NULL) {
                    lv_obj_update_layout(tw->root);
                }
            } else if (strcmp(tw->type, "media_player") == 0) {
                const cJSON *ic_col = cJSON_GetObjectItemCaseSensitive(entry, "icon_color");
                if (cJSON_IsString(ic_col) && ic_col->valuestring != NULL) {
                    ob_config_parse_hex_color(ic_col->valuestring, &tw->icon_color, NULL);
                }
                const cJSON *sc_j = cJSON_GetObjectItemCaseSensitive(entry, "show_cover");
                if (cJSON_IsBool(sc_j)) {
                    tw->show_cover = cJSON_IsTrue(sc_j);
                }
                const cJSON *cov_j = cJSON_GetObjectItemCaseSensitive(entry, "cover_asset_id");
                if (cov_j == NULL) {
                    cov_j = cJSON_GetObjectItemCaseSensitive(entry, "cover");
                }
                if (cov_j == NULL) {
                    cov_j = cJSON_GetObjectItemCaseSensitive(entry, "cover_asset");
                }
                if (cov_j != NULL) {
                    if (cJSON_IsString(cov_j) && cov_j->valuestring != NULL) {
                        snprintf(tw->cover_asset_id, sizeof(tw->cover_asset_id), "%s", cov_j->valuestring);
                    } else if (cJSON_IsNull(cov_j)) {
                        tw->cover_asset_id[0] = '\0';
                    }
                    update_media_player_cover(tw);
                }

                const cJSON *st_j = cJSON_GetObjectItemCaseSensitive(entry, "state");
                const cJSON *icon_j = cJSON_GetObjectItemCaseSensitive(entry, "icon");
                if (icon_j == NULL) {
                    icon_j = cJSON_GetObjectItemCaseSensitive(entry, "state_icon");
                }
                if (st_j != NULL || icon_j != NULL) {
                    const cJSON *st_style = NULL;
                    const char *st_txt = extract_text_field(st_j, &st_style);
                    if (st_style != NULL && tw->quaternary != NULL) {
                        apply_text_field_style_patch(tw->quaternary, st_style, "montserrat", 14, tw->icon_color);
                    }
                    update_media_player_state(
                        tw, st_j ? st_txt : NULL,
                        cJSON_IsString(icon_j) ? icon_j->valuestring : NULL);
                } else if (cJSON_IsBool(sc_j)) {
                    update_media_player_cover(tw);
                }

                const cJSON *t_j = cJSON_GetObjectItemCaseSensitive(entry, "title");
                if (t_j == NULL) {
                    t_j = cJSON_GetObjectItemCaseSensitive(entry, "media_title");
                }
                if (t_j != NULL && tw->primary != NULL) {
                    const cJSON *ts = NULL;
                    const char *tt = extract_text_field(t_j, &ts);
                    if (ts != NULL) {
                        apply_text_field_style_patch(tw->primary, ts, "montserrat", 18, lv_color_white());
                        lv_obj_set_height(tw->primary, lv_font_get_line_height(lv_obj_get_style_text_font(tw->primary, 0)));
                    }
                    set_label_text_if_changed(tw->primary, tt);
                }
                const cJSON *ar_j = cJSON_GetObjectItemCaseSensitive(entry, "artist");
                if (ar_j == NULL) {
                    ar_j = cJSON_GetObjectItemCaseSensitive(entry, "media_artist");
                }
                if (ar_j != NULL && tw->secondary != NULL) {
                    const cJSON *ars = NULL;
                    const char *art = extract_text_field(ar_j, &ars);
                    if (ars != NULL) {
                        apply_text_field_style_patch(tw->secondary, ars, "montserrat", 18, lv_color_white());
                        lv_obj_set_height(tw->secondary, lv_font_get_line_height(lv_obj_get_style_text_font(tw->secondary, 0)));
                    }
                    set_label_text_if_changed(tw->secondary, art);
                    lv_obj_t *ar_parent = lv_obj_get_parent(tw->secondary);
                    lv_obj_set_hidden(ar_parent != NULL ? ar_parent : tw->secondary, art[0] == '\0');
                }
                const cJSON *al_j = cJSON_GetObjectItemCaseSensitive(entry, "album");
                if (al_j == NULL) {
                    al_j = cJSON_GetObjectItemCaseSensitive(entry, "media_album_name");
                }
                if (al_j != NULL && tw->tertiary != NULL) {
                    const cJSON *als = NULL;
                    const char *alt = extract_text_field(al_j, &als);
                    if (als != NULL) {
                        apply_text_field_style_patch(tw->tertiary, als, "montserrat", 18, lv_color_white());
                        lv_obj_set_height(tw->tertiary, lv_font_get_line_height(lv_obj_get_style_text_font(tw->tertiary, 0)));
                    }
                    set_label_text_if_changed(tw->tertiary, alt);
                    lv_obj_t *al_parent = lv_obj_get_parent(tw->tertiary);
                    lv_obj_set_hidden(al_parent != NULL ? al_parent : tw->tertiary, alt[0] == '\0');
                }
            } else if (strcmp(tw->type, "icon") == 0) {
                const cJSON *ic_j = cJSON_GetObjectItemCaseSensitive(entry, "icon");
                const cJSON *ic_col = cJSON_GetObjectItemCaseSensitive(entry, "icon_color");
                if (cJSON_IsString(ic_col) && ic_col->valuestring != NULL) {
                    ob_config_parse_hex_color(ic_col->valuestring, &tw->icon_color, NULL);
                }
                if (tw->icon != NULL) {
                    if (cJSON_IsString(ic_j) && ic_j->valuestring != NULL) {
                        const lv_image_dsc_t *dsc = ob_storage_get_icon(ic_j->valuestring);
                        if (dsc != NULL) {
                            lv_image_set_src(tw->icon, dsc);
                            apply_image_recolor_for_dsc(tw->icon, dsc, tw->icon_color);
                        }
                    } else if (cJSON_IsString(ic_col)) {
                        lv_obj_set_style_image_recolor(tw->icon, tw->icon_color, 0);
                    }
                }
            } else if (strcmp(tw->type, "label") == 0) {
                const cJSON *t = cJSON_GetObjectItemCaseSensitive(entry, "text");
                if (t != NULL && tw->primary != NULL) {
                    const cJSON *ts = NULL;
                    const char *tt = extract_text_field(t, &ts);
                    if (ts != NULL) {
                        apply_text_field_style_patch(tw->primary, ts, "montserrat", 16, lv_color_white());
                    } else {
                        apply_text_field_style_patch(tw->primary, entry, "montserrat", 16, lv_color_white());
                    }
                    set_label_text_if_changed(tw->primary, tt);
                } else if (tw->primary != NULL) {
                    apply_text_field_style_patch(tw->primary, entry, "montserrat", 16, lv_color_white());
                }
            } else if (strcmp(tw->type, "arc_gauge") == 0) {
                const cJSON *v = cJSON_GetObjectItemCaseSensitive(entry, "value");
                if (tw->root != NULL && tw->primary != NULL) {
                    if (cJSON_IsString(v) && v->valuestring != NULL) {
                        int32_t next_val = atoi(v->valuestring);
                        if (lv_arc_get_value(tw->root) != next_val) {
                            lv_arc_set_value(tw->root, next_val);
                        }
                        set_label_text_if_changed(tw->primary, v->valuestring);
                    } else if (cJSON_IsNumber(v)) {
                        char vbuf[24];
                        snprintf(vbuf, sizeof(vbuf), "%g", v->valuedouble);
                        if (lv_arc_get_value(tw->root) != v->valueint) {
                            lv_arc_set_value(tw->root, v->valueint);
                        }
                        set_label_text_if_changed(tw->primary, vbuf);
                    }
                    if (cJSON_HasObjectItem(entry, "color")) {
                        lv_obj_set_style_arc_color(
                            tw->root, json_color(entry, "color", lv_color_hex(0x38BDF8)), LV_PART_INDICATOR);
                    }
                }
            } else if (strcmp(tw->type, "bar_graph") == 0) {
                render_bar_graph_bars(tw, entry);
            } else if (strcmp(tw->type, "canvas") == 0) {
                render_canvas_ops(tw, entry);
            }
        }
    }

    if (cJSON_IsObject(bars)) {
        const cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, bars) {
            if (is_global) {
                bool overridden = false;
                if (ob_config_lock()) {
                    const cJSON *page = ob_config_get_page_locked(s_active_page_idx);
                    const cJSON *p_bars = cJSON_GetObjectItemCaseSensitive(page, "bars");
                    overridden = (cJSON_IsObject(p_bars) && cJSON_HasObjectItem(p_bars, entry->string));
                    ob_config_unlock();
                }
                if (overridden) {
                    continue;
                }
            }
            for (uint8_t bar = 1; bar <= s_topology.bar_count && bar <= 3; bar++) {
                for (uint8_t s = 0; s < 2; s++) {
                    char slot_name[16];
                    ob_btn_side_t side = (s == 0) ? OB_BTN_SIDE_LEFT : OB_BTN_SIDE_RIGHT;
                    ob_config_slot_name(bar, side, slot_name, sizeof(slot_name));
                    if (strcmp(slot_name, entry->string) == 0) {
                        uint8_t ui_idx = (uint8_t)((bar - 1U) * 2U + s);
                        render_bar_slot(ui_idx, entry, true);
                    }
                }
            }
        }
    }
}

static void update_rtc_clocks(void)
{
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char tbuf[32];

    for (size_t i = 0; i < MAX_TRACKED_WIDGETS; i++) {
        if (s_widgets[i].in_use && strcmp(s_widgets[i].type, "clock") == 0 && s_widgets[i].primary != NULL) {
            strftime(tbuf, sizeof(tbuf), s_widgets[i].fmt[0] ? s_widgets[i].fmt : "%H:%M", &tm_now);
            set_label_text_if_changed(s_widgets[i].primary, tbuf);
        }
    }
}

static void show_test_text_on_core1(const char *text)
{
    const char *display_txt = (text != NULL && text[0] != '\0') ? text : "HELLO";
    display_spi_notify_activity();

    lv_display_set_default(s_main_disp);
    lv_obj_t *top = lv_display_get_layer_top(s_main_disp);
    if (top != NULL) {
        lv_obj_set_hidden(top, true);
    }

    lv_obj_t *old_test = s_test_screen;
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scrollable(scr, false);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x001F5B), 0);

    lv_obj_t *lbl = lv_label_create(scr);
#if LV_FONT_MONTSERRAT_28
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_28, 0);
#elif LV_FONT_MONTSERRAT_20
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
#elif LV_FONT_MONTSERRAT_14
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
#else
    lv_obj_set_style_text_font(lbl, LV_FONT_DEFAULT, 0);
#endif
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_label_set_text(lbl, display_txt);
    lv_obj_center(lbl);

    uint32_t flushes_before = s_flush_count;
    s_test_screen = scr;
    lv_screen_load(scr);
    if (old_test != NULL) {
        lv_obj_delete(old_test);
    }
    lv_obj_invalidate(scr);
    lv_refr_now(s_main_disp);
    uint32_t flushes_ran = s_flush_count - flushes_before;

    ESP_LOGI(TAG, "ob_ui_show_test_text(\"%s\"): common_flush_cb ran %lu times (total=%lu)",
             display_txt, (unsigned long)flushes_ran, (unsigned long)s_flush_count);
}

#define OTA_BAR_TRACK_W 220
#define OTA_BAR_TRACK_H 10

static void render_ota_status_on_core1(bool active, uint8_t pct, const char *status_text)
{
    if (s_main_disp == NULL) {
        return;
    }
    lv_display_set_default(s_main_disp);
    lv_obj_t *sys = lv_display_get_layer_sys(s_main_disp);
    if (sys == NULL) {
        return;
    }

    if (!active) {
        if (s_ota_overlay != NULL) {
            lv_obj_delete(s_ota_overlay);
            s_ota_overlay = NULL;
            s_ota_status_lbl = NULL;
            s_ota_bar_fill = NULL;
        }
        return;
    }

    display_spi_notify_activity();

    if (s_ota_overlay == NULL) {
        lv_obj_t *backdrop = lv_obj_create(sys);
        lv_obj_remove_style_all(backdrop);
        lv_obj_set_scrollbar_mode(backdrop, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scrollable(backdrop, false);
        lv_obj_set_size(backdrop, OB_MAIN_WIDTH, OB_MAIN_HEIGHT);
        lv_obj_set_pos(backdrop, 0, 0);
        lv_obj_set_style_bg_opa(backdrop, LV_OPA_80, 0);
        lv_obj_set_style_bg_color(backdrop, lv_color_black(), 0);

        lv_obj_t *card = lv_obj_create(backdrop);
        lv_obj_remove_style_all(card);
        lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scrollable(card, false);
        lv_obj_set_size(card, 268, 118);
        lv_obj_center(card);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(0x0F172A), 0);
        lv_obj_set_style_border_width(card, 2, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(0x38BDF8), 0);
        lv_obj_set_style_radius(card, 10, 0);
        lv_obj_set_style_pad_all(card, 14, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(card, 10, 0);

        lv_obj_t *title = lv_label_create(card);
        lv_obj_set_style_text_font(title, ob_font_for_size(18), 0);
        lv_obj_set_style_text_color(title, lv_color_hex(0x38BDF8), 0);
        lv_label_set_text(title, "OTA Update in Progress");

        lv_obj_t *status = lv_label_create(card);
        lv_obj_set_style_text_font(status, ob_font_for_size(14), 0);
        lv_obj_set_style_text_color(status, lv_color_white(), 0);
        lv_label_set_text(status, "Starting...");

        lv_obj_t *track = lv_obj_create(card);
        lv_obj_remove_style_all(track);
        lv_obj_set_scrollbar_mode(track, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scrollable(track, false);
        lv_obj_set_size(track, OTA_BAR_TRACK_W, OTA_BAR_TRACK_H);
        lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(track, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_radius(track, 5, 0);

        lv_obj_t *fill = lv_obj_create(track);
        lv_obj_remove_style_all(fill);
        lv_obj_set_pos(fill, 0, 0);
        lv_obj_set_size(fill, 0, OTA_BAR_TRACK_H);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(fill, lv_color_hex(0x22C55E), 0);
        lv_obj_set_style_radius(fill, 5, 0);

        s_ota_overlay = backdrop;
        s_ota_status_lbl = status;
        s_ota_bar_fill = fill;
    }

    if (pct > 100U) {
        pct = 100U;
    }
    if (s_ota_status_lbl != NULL) {
        lv_label_set_text(s_ota_status_lbl, (status_text && status_text[0]) ? status_text : "Updating...");
    }
    if (s_ota_bar_fill != NULL) {
        int32_t w = (int32_t)(((uint32_t)OTA_BAR_TRACK_W * (uint32_t)pct) / 100U);
        lv_obj_set_width(s_ota_bar_fill, w);
    }
    lv_refr_now(s_main_disp);
}

static void render_info_modal_on_core1(bool show, const char *title_text, const char *body_text)
{
    if (s_main_disp == NULL) {
        return;
    }
    lv_display_set_default(s_main_disp);
    lv_obj_t *sys = lv_display_get_layer_sys(s_main_disp);
    if (sys == NULL) {
        return;
    }

    if (!show) {
        if (s_info_overlay != NULL) {
            lv_obj_delete(s_info_overlay);
            s_info_overlay = NULL;
            s_info_title_lbl = NULL;
            s_info_body_lbl = NULL;
            lv_refr_now(s_main_disp);
        }
        return;
    }

    display_spi_notify_activity();

    if (s_info_overlay == NULL) {
        lv_obj_t *backdrop = lv_obj_create(sys);
        lv_obj_remove_style_all(backdrop);
        lv_obj_set_scrollbar_mode(backdrop, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scrollable(backdrop, false);
        lv_obj_set_size(backdrop, OB_MAIN_WIDTH, OB_MAIN_HEIGHT);
        lv_obj_set_pos(backdrop, 0, 0);
        lv_obj_set_style_bg_opa(backdrop, LV_OPA_80, 0);
        lv_obj_set_style_bg_color(backdrop, lv_color_black(), 0);

        lv_obj_t *card = lv_obj_create(backdrop);
        lv_obj_remove_style_all(card);
        lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scrollable(card, false);
        lv_obj_set_size(card, 292, 212);
        lv_obj_center(card);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(0x0F172A), 0);
        lv_obj_set_style_border_width(card, 2, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(0x38BDF8), 0);
        lv_obj_set_style_radius(card, 10, 0);
        lv_obj_set_style_pad_all(card, 12, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(card, 6, 0);

        lv_obj_t *title = lv_label_create(card);
        lv_obj_set_style_text_font(title, ob_font_for_size(16), 0);
        lv_obj_set_style_text_color(title, lv_color_hex(0x38BDF8), 0);
        lv_obj_set_width(title, 264);
        lv_label_set_text(title, "HomeButton Info");

        lv_obj_t *body = lv_label_create(card);
        lv_obj_set_style_text_font(body, ob_font_for_size(14), 0);
        lv_obj_set_style_text_color(body, lv_color_white(), 0);
        lv_obj_set_width(body, 264);
        lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
        lv_label_set_text(body, "");

        s_info_overlay = backdrop;
        s_info_title_lbl = title;
        s_info_body_lbl = body;
    }

    if (s_info_title_lbl != NULL) {
        lv_label_set_text(s_info_title_lbl, (title_text && title_text[0]) ? title_text : "HomeButton Info");
    }
    if (s_info_body_lbl != NULL) {
        lv_label_set_text(s_info_body_lbl, (body_text != NULL) ? body_text : "");
    }
    lv_refr_now(s_main_disp);
}

static void hide_config_push_dot_on_core1(void)
{
    if (s_config_push_dot != NULL) {
        if (s_main_disp != NULL) {
            lv_display_set_default(s_main_disp);
        }
        lv_obj_delete(s_config_push_dot);
        s_config_push_dot = NULL;
    }
    s_config_push_dot_hide_ms = 0;
    s_config_push_dot_is_receiving = false;
}

static void show_config_push_dot_on_core1(bool done)
{
    if (s_main_disp == NULL) {
        return;
    }
    lv_display_set_default(s_main_disp);
    lv_obj_t *sys = lv_display_get_layer_sys(s_main_disp);
    if (sys == NULL) {
        return;
    }
    bool was_receiving = (s_config_push_dot != NULL && s_config_push_dot_is_receiving);
    if (s_config_push_dot == NULL) {
        lv_obj_t *dot = lv_obj_create(sys);
        lv_obj_remove_style_all(dot);
        lv_obj_set_scrollbar_mode(dot, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scrollable(dot, false);
        lv_obj_set_size(dot, CONFIG_PUSH_DOT_SIZE, CONFIG_PUSH_DOT_SIZE);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_align(dot, LV_ALIGN_BOTTOM_LEFT,
                     (OB_MAIN_WIDTH / 4) - (CONFIG_PUSH_DOT_SIZE / 2), -6);
        s_config_push_dot = dot;
    }
    lv_obj_set_style_bg_color(
        s_config_push_dot,
        done ? lv_color_hex(0x22C55E) : lv_color_hex(0xF59E0B),
        0);
    s_config_push_dot_is_receiving = !done;
    s_config_push_dot_hide_ms =
        (esp_timer_get_time() / 1000) + (done ? CONFIG_PUSH_DOT_DURATION_MS : CONFIG_PUSH_DOT_RX_TIMEOUT_MS);
    if (!done && !was_receiving) {
        /* Paint orange immediately before incoming LittleFS writes or full UI rebuilds. */
        lv_refr_now(s_main_disp);
    }
}

static void queue_icon_invalidation_on_core1(const char *asset_id)
{
    if (asset_id == NULL || asset_id[0] == '\0') {
        return;
    }
    for (size_t i = 0; i < s_pending_invalid_count; i++) {
        if (strcmp(s_pending_invalid_icons[i], asset_id) == 0) {
            return;
        }
    }
    if (s_pending_invalid_count < MAX_PENDING_INVALID_ICONS) {
        snprintf(s_pending_invalid_icons[s_pending_invalid_count],
                 sizeof(s_pending_invalid_icons[0]), "%s", asset_id);
        s_pending_invalid_count++;
    }
}

static void flush_full_render_on_core1(void)
{
    if (s_pending_invalid_count > 0) {
        detach_all_lv_images_on_core1();
        for (size_t i = 0; i < s_pending_invalid_count; i++) {
            ob_storage_invalidate_icon_cache(s_pending_invalid_icons[i]);
        }
        s_pending_invalid_count = 0;
    }
    render_full_ui_on_core1();
}

static void ui_core1_task(void *arg)
{
    (void)arg;
    int64_t last_clock_ms = 0;
    int64_t deferred_icon_render_ms = 0;
    render_full_ui_on_core1();

    while (1) {
        bool need_full_render = false;
        bool config_reloaded = false;
        ui_msg_t msg;
        while (xQueueReceive(s_ui_queue, &msg, 0) == pdTRUE) {
            switch (msg.type) {
            case UI_MSG_SYNC_RECEIVING:
                show_config_push_dot_on_core1(false);
                break;
            case UI_MSG_RELOAD_CONFIG:
                need_full_render = true;
                config_reloaded = true;
                deferred_icon_render_ms = 0;
                break;
            case UI_MSG_ICON_READY: {
                bool handled_cover = false;
                if (msg.data.asset_id[0] != '\0') {
                    bool matched_media_widget = false;
                    for (size_t i = 0; i < MAX_TRACKED_WIDGETS; i++) {
                        if (s_widgets[i].in_use &&
                            strcmp(s_widgets[i].type, "media_player") == 0 &&
                            strcmp(s_widgets[i].cover_asset_id, msg.data.asset_id) == 0) {
                            matched_media_widget = true;
                            if (!need_full_render && deferred_icon_render_ms == 0 &&
                                s_widgets[i].cover_img != NULL) {
                                lv_image_set_src(s_widgets[i].cover_img, NULL);
                            }
                        }
                    }
                    if (matched_media_widget) {
                        if (!need_full_render && deferred_icon_render_ms == 0) {
                            ob_storage_invalidate_icon_cache(msg.data.asset_id);
                            for (size_t i = 0; i < MAX_TRACKED_WIDGETS; i++) {
                                if (s_widgets[i].in_use &&
                                    strcmp(s_widgets[i].type, "media_player") == 0 &&
                                    strcmp(s_widgets[i].cover_asset_id, msg.data.asset_id) == 0) {
                                    update_media_player_cover(&s_widgets[i]);
                                }
                            }
                            handled_cover = true;
                        }
                    } else if (strncmp(msg.data.asset_id, "media_cover", 11) == 0) {
                        /* No active media_player widget uses this cover; evict old cached cover
                         * safely without forcing an unnecessary full redraw of the current page. */
                        ob_storage_invalidate_icon_cache(msg.data.asset_id);
                        handled_cover = true;
                    }
                }
                if (!handled_cover) {
                    if (s_pending_invalid_count >= MAX_PENDING_INVALID_ICONS) {
                        flush_full_render_on_core1();
                        deferred_icon_render_ms = 0;
                    }
                    queue_icon_invalidation_on_core1(msg.data.asset_id);
                    if (s_config_push_dot_is_receiving && !need_full_render) {
                        /* Keep current UI visible while sync icons stream in; rebuild once on ui.config. */
                        deferred_icon_render_ms = (esp_timer_get_time() / 1000) + ICON_BATCH_COALESCE_MS;
                    } else {
                        need_full_render = true;
                        deferred_icon_render_ms = 0;
                    }
                }
                break;
            }
            case UI_MSG_PATCH:
                if (msg.data.patch_root != NULL) {
                    if (need_full_render || deferred_icon_render_ms != 0) {
                        flush_full_render_on_core1();
                        need_full_render = false;
                        deferred_icon_render_ms = 0;
                    }
                    apply_patch_on_core1(msg.data.patch_root);
                    cJSON_Delete(msg.data.patch_root);
                }
                break;
            case UI_MSG_PAGE_SWITCH: {
                int count = ob_config_get_page_count();
                if (count > 0) {
                    if (msg.data.page.page_id[0] != '\0') {
                        int idx = ob_config_find_page_index(msg.data.page.page_id);
                        if (idx >= 0) s_active_page_idx = idx;
                    } else if (msg.data.page.delta != 0) {
                        s_active_page_idx = (s_active_page_idx + msg.data.page.delta + count) % count;
                    }
                    if (msg.data.page.wake) {
                        display_spi_notify_activity();
                    }
                    need_full_render = true;
                    deferred_icon_render_ms = 0;
                }
                break;
            }
            case UI_MSG_LINK_STATUS:
                s_link_connected = msg.data.link_connected;
                if (s_splash_status_lbl != NULL) {
                    lv_obj_set_style_text_color(
                        s_splash_status_lbl,
                        s_link_connected ? lv_color_hex(0x38BDF8) : lv_color_hex(0xF59E0B),
                        0);
                    lv_label_set_text(
                        s_splash_status_lbl,
                        s_link_connected ? "Studio connected — waiting for config" : "Waiting for HomeButton Studio...");
                }
                for (size_t i = 0; i < MAX_TRACKED_WIDGETS; i++) {
                    if (s_widgets[i].in_use && strcmp(s_widgets[i].type, "status_dot") == 0 &&
                        s_widgets[i].primary != NULL) {
                        lv_obj_set_style_bg_color(
                            s_widgets[i].primary,
                            s_link_connected ? lv_color_hex(0x22C55E) : lv_color_hex(0xEF4444),
                            0);
                    }
                }
                break;
            case UI_MSG_SHOW_TEST_TEXT:
                show_test_text_on_core1(msg.data.test_text);
                break;
            case UI_MSG_OTA_STATUS:
                render_ota_status_on_core1(msg.data.ota.active, msg.data.ota.pct, msg.data.ota.text);
                break;
            case UI_MSG_INFO_MODAL:
                render_info_modal_on_core1(msg.data.info.show, msg.data.info.title, msg.data.info.body);
                free(msg.data.info.body);
                break;
            }
        }

        int64_t now_ms = esp_timer_get_time() / 1000;
        if (!need_full_render && deferred_icon_render_ms != 0 && now_ms >= deferred_icon_render_ms) {
            need_full_render = true;
            deferred_icon_render_ms = 0;
        }
        if (need_full_render) {
            flush_full_render_on_core1();
            deferred_icon_render_ms = 0;
        }
        if (config_reloaded && ob_config_get_rev() > 0) {
            show_config_push_dot_on_core1(true);
        }

        if (s_config_push_dot != NULL && now_ms >= s_config_push_dot_hide_ms) {
            hide_config_push_dot_on_core1();
        }
        if (now_ms - last_clock_ms >= 1000) {
            last_clock_ms = now_ms;
            update_rtc_clocks();
        }

        uint32_t delay_ms = lv_timer_handler();
        if (delay_ms < 5) delay_ms = 5;
        if (delay_ms > 30) delay_ms = 30;
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

void ob_ui_set_boot_context(bool provisioned, const char *mac_colon, const char *mac_compact)
{
    s_boot_provisioned = provisioned;
    if (mac_colon != NULL && mac_colon[0] != '\0') {
        snprintf(s_boot_mac_colon, sizeof(s_boot_mac_colon), "%s", mac_colon);
    }
    if (mac_compact != NULL && mac_compact[0] != '\0') {
        snprintf(s_boot_mac_compact, sizeof(s_boot_mac_compact), "%s", mac_compact);
    }
}

esp_err_t ob_ui_init(const ob_mcp_topology_t *topology)
{
    if (topology != NULL) {
        s_topology = *topology;
    } else {
        s_topology = i2c_mcp23008_get_topology();
    }

    s_ui_queue = xQueueCreate(UI_QUEUE_LEN, sizeof(ui_msg_t));
    if (s_ui_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    lv_init();
    register_ob_fs_and_decoder();

    const esp_timer_create_args_t tick_args = {
        .callback = lv_tick_cb,
        .name = "ob_lv_tick",
    };
    esp_timer_handle_t tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&tick_args, &tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, 5000));

    uint8_t *dma_buf1 = NULL;
    uint8_t *dma_buf2 = NULL;
    size_t dma_each_bytes = 0;
    display_spi_get_dma_buffers(&dma_buf1, &dma_buf2, &dma_each_bytes);

    /* Main 320x240 display */
    s_main_tag.slot_idx = (s_topology.display_slot >= 0) ? (uint8_t)s_topology.display_slot : 0;
    s_main_disp = lv_display_create(OB_MAIN_WIDTH, OB_MAIN_HEIGHT);
    lv_display_set_color_format(s_main_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_main_disp, dma_buf1, dma_buf2, (uint32_t)dma_each_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_user_data(s_main_disp, &s_main_tag);
    lv_display_set_flush_cb(s_main_disp, common_flush_cb);
    lv_display_set_flush_wait_cb(s_main_disp, common_flush_wait_cb);

    s_page_screen = lv_screen_active();
    lv_obj_set_scrollbar_mode(s_page_screen, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scrollable(s_page_screen, false);
    lv_obj_set_style_bg_color(s_page_screen, lv_color_black(), 0);

    lv_obj_t *top_layer = lv_display_get_layer_top(s_main_disp);
    if (top_layer != NULL) {
        lv_obj_set_scrollbar_mode(top_layer, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scrollable(top_layer, false);
    }
    lv_obj_t *sys_layer = lv_display_get_layer_sys(s_main_disp);
    if (sys_layer != NULL) {
        lv_obj_set_scrollbar_mode(sys_layer, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scrollable(sys_layer, false);
    }

    /* 2 * bar_count 160x80 mini-displays sharing the same internal DMA buffer */
    for (uint8_t bar = 1; bar <= s_topology.bar_count && bar <= 3; bar++) {
        uint8_t bslot = s_topology.bar_slots[bar - 1U];
        for (uint8_t s = 0; s < 2; s++) {
            uint8_t idx = (uint8_t)((bar - 1U) * 2U + s);
            s_bar_tags[idx].slot_idx = bslot;
            s_bar_tags[idx].side = (s == 0) ? OB_BTN_SIDE_LEFT : OB_BTN_SIDE_RIGHT;

            lv_display_t *d = lv_display_create(OB_BAR_WIDTH, OB_BAR_HEIGHT);
            lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
            lv_display_set_buffers(d, dma_buf1, dma_buf2, (uint32_t)dma_each_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
            lv_display_set_user_data(d, &s_bar_tags[idx]);
            lv_display_set_flush_cb(d, common_flush_cb);
            lv_display_set_flush_wait_cb(d, common_flush_wait_cb);
            s_bar_disps[idx] = d;

            lv_display_set_default(d);
            lv_obj_t *scr = lv_screen_active();
            lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);
            lv_obj_set_scrollable(scr, false);
            lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
            lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(scr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_hor(scr, 8, 0);
            lv_obj_set_style_pad_column(scr, 8, 0);

            lv_obj_t *icon = lv_image_create(scr);
            lv_obj_set_hidden(icon, true);

            lv_obj_t *txt_col = lv_obj_create(scr);
            lv_obj_remove_style_all(txt_col);
            lv_obj_set_size(txt_col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(txt_col, LV_FLEX_FLOW_COLUMN);

            lv_obj_t *sub = lv_label_create(txt_col);
            lv_obj_set_style_text_font(sub, ob_font_for_size(18), 0);
            lv_obj_set_style_text_color(sub, lv_color_hex(0xFFC800), 0);
            lv_label_set_text(sub, "");

            lv_obj_t *lbl = lv_label_create(txt_col);
            lv_obj_set_style_text_font(lbl, ob_font_for_size(24), 0);
            lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
            lv_label_set_text(lbl, "");

            s_bar_ui[idx].screen = scr;
            s_bar_ui[idx].icon = icon;
            s_bar_ui[idx].txt_col = txt_col;
            s_bar_ui[idx].label = lbl;
            s_bar_ui[idx].sub = sub;
        }
    }

    lv_display_set_default(s_main_disp);
    ESP_LOGI(TAG, "LVGL 9 UI initialized (main + %u bar displays) on Core 1",
             (unsigned)(s_topology.bar_count * 2U));
    BaseType_t ok = xTaskCreatePinnedToCore(
        ui_core1_task,
        "ob_lvgl_core1",
        8192,
        NULL,
        5,
        NULL,
        1 /* Core 1: LVGL rendering & LittleFS */
    );
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}

int ob_ui_get_active_page_index(void)
{
    return s_active_page_idx;
}

static esp_err_t post_msg(const ui_msg_t *msg)
{
    if (s_ui_queue == NULL) return ESP_ERR_INVALID_STATE;
    if (xQueueSend(s_ui_queue, msg, pdMS_TO_TICKS(200)) == pdTRUE) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "UI queue full; dropped message type=%d", (int)msg->type);
    return ESP_ERR_TIMEOUT;
}

esp_err_t ob_ui_post_sync_receiving(void)
{
    ui_msg_t m = {.type = UI_MSG_SYNC_RECEIVING};
    return post_msg(&m);
}

esp_err_t ob_ui_post_reload_config(void)
{
    ui_msg_t m = {.type = UI_MSG_RELOAD_CONFIG};
    return post_msg(&m);
}

esp_err_t ob_ui_post_patch(cJSON *patch_root)
{
    if (patch_root == NULL) return ESP_ERR_INVALID_ARG;
    ui_msg_t m = {.type = UI_MSG_PATCH};
    m.data.patch_root = patch_root;
    esp_err_t err = post_msg(&m);
    if (err != ESP_OK) {
        cJSON_Delete(patch_root);
    }
    return err;
}

esp_err_t ob_ui_post_page_switch(const char *page_id, int delta, bool wake)
{
    ui_msg_t m = {.type = UI_MSG_PAGE_SWITCH};
    if (page_id != NULL) {
        snprintf(m.data.page.page_id, sizeof(m.data.page.page_id), "%s", page_id);
    }
    m.data.page.delta = delta;
    m.data.page.wake = wake;
    return post_msg(&m);
}

esp_err_t ob_ui_post_link_status(bool connected)
{
    ui_msg_t m = {.type = UI_MSG_LINK_STATUS};
    m.data.link_connected = connected;
    return post_msg(&m);
}

esp_err_t ob_ui_post_icon_ready(const char *asset_id)
{
    ui_msg_t m = {.type = UI_MSG_ICON_READY};
    if (asset_id != NULL) {
        snprintf(m.data.asset_id, sizeof(m.data.asset_id), "%s", asset_id);
    }
    return post_msg(&m);
}

esp_err_t ob_ui_show_test_text(const char *text)
{
    ui_msg_t m = {.type = UI_MSG_SHOW_TEST_TEXT};
    snprintf(m.data.test_text, sizeof(m.data.test_text), "%s",
             (text != NULL && text[0] != '\0') ? text : "HELLO");
    return post_msg(&m);
}

esp_err_t ob_ui_post_ota_status(bool active, uint8_t pct, const char *status_text)
{
    ui_msg_t m = {.type = UI_MSG_OTA_STATUS};
    m.data.ota.active = active;
    m.data.ota.pct = pct;
    snprintf(m.data.ota.text, sizeof(m.data.ota.text), "%s",
             (status_text != NULL) ? status_text : "");
    return post_msg(&m);
}

esp_err_t ob_ui_post_info_modal(bool show, const char *title, const char *body)
{
    ui_msg_t m = {.type = UI_MSG_INFO_MODAL};
    m.data.info.show = show;
    if (title != NULL) {
        snprintf(m.data.info.title, sizeof(m.data.info.title), "%s", title);
    }
    if (show && body != NULL) {
        m.data.info.body = strdup(body);
        if (m.data.info.body == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    esp_err_t err = post_msg(&m);
    if (err != ESP_OK) {
        free(m.data.info.body);
    }
    return err;
}
