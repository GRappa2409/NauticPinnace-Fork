#pragma once
// Large digit fonts with packed bitmaps - see packed_font.c.
#ifdef LV_LVGL_H_INCLUDE_SIMPLE
    #include "lvgl.h"
#else
    #include "lvgl/lvgl.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Bytes of the largest unpacked glyph of any packed font in this folder
// (checked by the decoder: a glyph that does not fit is not drawn).
#define PACKED_FONT_BUF_BYTES 11500

// The unpacking buffer. Call once, before the first packed glyph is drawn.
void packed_font_set_buffer(void *buf, uint32_t bytes);

// lv_font_t.get_glyph_bitmap of the generated fonts. The result is valid until
// the next call, like that of LVGL's own compressed fonts.
const uint8_t *packed_font_get_bitmap(const lv_font_t *font, uint32_t letter);

#ifdef __cplusplus
}
#endif
