// ============================================================================
// packed_font.c - unpacks the glyphs of the large digit fonts.
//
// Format: tools/lvgl_font.py, pack_glyph(). LVGL has a compressed font format
// of its own, but it unpacks into a block from the LVGL pool, which is small
// and fragmented on these boards; here the buffer comes from the PSRAM arena,
// once, at boot (DisplayManager::begin()).
//
// LVGL asks for a glyph once per draw-buffer strip it touches. The last glyph
// is kept, so a repeated request costs nothing.
// ============================================================================
#include "packed_font.h"

static uint8_t *s_buf;
static uint32_t s_cap;
static const lv_font_t *s_lastFont;
static uint32_t s_lastLetter;

void packed_font_set_buffer(void *buf, uint32_t bytes) {
    s_buf = (uint8_t *)buf;
    s_cap = buf ? bytes : 0;
    s_lastFont = NULL;
}

const uint8_t *packed_font_get_bitmap(const lv_font_t *font, uint32_t letter) {
    const lv_font_fmt_txt_dsc_t *fd = (const lv_font_fmt_txt_dsc_t *)font->dsc;
    const lv_font_fmt_txt_cmap_t *cm = &fd->cmaps[0];     // the generator writes one
    if (!s_buf || letter < cm->range_start) return NULL;
    if (font == s_lastFont && letter == s_lastLetter) return s_buf;

    const lv_font_fmt_txt_glyph_dsc_t *g = NULL;
    for (uint16_t i = 0; i < cm->list_length; i++)
        if (cm->unicode_list[i] == letter - cm->range_start) {
            g = &fd->glyph_dsc[cm->glyph_id_start + i];
            break;
        }
    if (!g) return NULL;
    const uint32_t w = g->box_w, total = w * g->box_h;
    if (total == 0 || (total + 1) / 2 > s_cap) return NULL;

    const uint8_t *in = &fd->glyph_bitmap[g->bitmap_index];
    uint32_t ni = 0, px = 0;
    #define NIBBLE()  ((ni++ & 1) ? (in[(ni - 1) >> 1] & 0x0F) : (in[(ni - 1) >> 1] >> 4))
    #define PUT(v)    do { if (px & 1) s_buf[px >> 1] |= (uint8_t)(v); \
                           else        s_buf[px >> 1]  = (uint8_t)((v) << 4); px++; } while (0)
    while (px < total) {
        const uint8_t v = NIBBLE();
        if (v != 0 && v != 15) { PUT(v); continue; }
        uint32_t n = NIBBLE();
        if (n == 0) {                                     // rows equal to the last one
            n = NIBBLE() * w;
            if (n == 0 || px < w) return NULL;            // not a stream of ours
            for (; n && px < total; n--) {
                const uint32_t q = px - w;
                const uint8_t  c = (q & 1) ? (s_buf[q >> 1] & 0x0F) : (s_buf[q >> 1] >> 4);
                PUT(c);
            }
            continue;
        }
        if (n & 8) n = ((n & 7) << 4) | NIBBLE();
        for (; n && px < total; n--) PUT(v);
    }
    #undef NIBBLE
    #undef PUT
    s_lastFont   = font;
    s_lastLetter = letter;
    return s_buf;
}
