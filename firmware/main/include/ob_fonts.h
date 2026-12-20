#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_font_t ob_font_12;
extern const lv_font_t ob_font_14;
extern const lv_font_t ob_font_20;
extern const lv_font_t ob_font_24;
extern const lv_font_t ob_font_32;

/* Optional custom TTF-converted font arrays (define OB_HAVE_FONT_* when linked):
 * - montserrat (bpp 8, 0x20-0x7E,0xB0,0x20AC): 14, 16, 18, 24, 28
 * - 7segment   (bpp 4, 0x20-0x7E,0xB0,0x20AC): 24, 64
 */
#ifdef OB_HAVE_FONT_MONTSERRAT_14
LV_FONT_DECLARE(ob_font_montserrat_14);
#endif
#ifdef OB_HAVE_FONT_MONTSERRAT_16
LV_FONT_DECLARE(ob_font_montserrat_16);
#endif
#ifdef OB_HAVE_FONT_MONTSERRAT_18
LV_FONT_DECLARE(ob_font_montserrat_18);
#endif
#ifdef OB_HAVE_FONT_MONTSERRAT_24
LV_FONT_DECLARE(ob_font_montserrat_24);
#endif
#ifdef OB_HAVE_FONT_MONTSERRAT_28
LV_FONT_DECLARE(ob_font_montserrat_28);
#endif
#ifdef OB_HAVE_FONT_7SEGMENT_24
LV_FONT_DECLARE(ob_font_7segment_24);
#endif
#ifdef OB_HAVE_FONT_7SEGMENT_64
LV_FONT_DECLARE(ob_font_7segment_64);
#endif

/**
 * @brief Resolve a font family ("montserrat", "7segment") and pixel size
 *        to a custom embedded font or temporary LVGL built-in fallback font.
 */
const lv_font_t *ob_font_resolve(const char *family, int size);

/**
 * @brief Map legacy integer font size to embedded Montserrat/fallback LVGL font.
 */
const lv_font_t *ob_font_for_size(int size);

/**
 * @brief Return a built-in LVGL font containing FontAwesome symbols (LV_SYMBOL_*).
 */
const lv_font_t *ob_font_symbol_for_size(int size);

#ifdef __cplusplus
}
#endif
