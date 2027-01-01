#include "ValueFit.h"
#include "Theme.h"
#include <stdio.h>
#include <string.h>

// Digits, '.', '-' and space only (tools/gen_depth_font.py --digits).
LV_FONT_DECLARE(grid_font_64);
LV_FONT_DECLARE(grid_font_128);
LV_FONT_DECLARE(grid_font_160);
LV_FONT_DECLARE(grid_font_224);

static const char *const kSizeKeys[] = { "auto", "large", "medium", "classic" };

const char *valueSizeKey(uint8_t mode) { return kSizeKeys[mode <= VALUE_SIZE_CLASSIC ? mode : 0]; }
uint8_t valueSizeFromKey(const char *key, uint8_t fallback) {
    if (key)
        for (uint8_t i = 0; i <= VALUE_SIZE_CLASSIC; i++)
            if (strcmp(key, kSizeKeys[i]) == 0) return i;
    return fallback;
}

namespace {

// Largest first. montserratBySize() snaps to the sizes this board compiled in,
// so neighbouring rungs may be the same font - harmless.
constexpr int RUNGS = 13;
const lv_font_t *rung(int i) {
    switch (i) {
        case 0: return &grid_font_224;
        case 1: return &depth_font_192;
        case 2: return &grid_font_160;
        case 3: return &grid_font_128;
        case 4: return &depth_font_96;
        case 5: return &grid_font_64;
        default: break;
    }
    static const uint8_t px[RUNGS - 6] = { 48, 40, 32, 24, 20, 16, 14 };
    return montserratBySize(px[(i < RUNGS ? i : RUNGS - 1) - 6]);
}
int rungOf(const lv_font_t *f) {
    for (int i = 0; i < RUNGS; i++) if (rung(i) == f) return i;
    return RUNGS - 1;
}

lv_coord_t textW(const char *t, const lv_font_t *f) {
    return lv_txt_get_width(t, (uint32_t)strlen(t), f, 0, LV_TEXT_FLAG_NONE);
}
// Height of a digit, and where its middle sits below the top of the line.
void digitBox(const lv_font_t *f, lv_coord_t &h, lv_coord_t &mid) {
    lv_font_glyph_dsc_t g;
    if (!lv_font_get_glyph_dsc(f, &g, '8', 0)) { h = f->line_height; mid = h / 2; return; }
    h   = g.box_h;
    mid = f->line_height - f->base_line - g.ofs_y - g.box_h / 2;
}

} // namespace

void ValueFit::sample(char *buf, size_t sz, const char *key, int dec) {
    // Integer digits (with sign) the field normally needs.
    static const struct { const char *key; const char *digits; } K[] = {
        {"sog", "00"},  {"stw", "00"},  {"aws", "00"}, {"tws", "00"}, {"depth", "00"},
        {"awa", "-000"}, {"twa", "-000"}, {"lat", "-00"}, {"lon", "-000"},
        {"rudder", "-00"}, {"roll", "-00"}, {"pitch", "-00"}, {"variation", "-00"},
        {"rot", "-000"}, {"heave", "-0"}, {"waveht", "0"}, {"waveper", "00"},
        {"battv", "00"}, {"fuel", "00"}, {"rpm", "0000"}, {"oil", "0000"},
        {"hours", "0000"}, {"log", "00000"},
    };
    const char *d = "000";                    // courses, temperatures, sk1..sk8
    if (key)
        for (const auto &k : K) if (strcmp(k.key, key) == 0) { d = k.digits; break; }
    if (dec < 0) dec = 0;
    if (dec > 5) dec = 5;
    if (dec) snprintf(buf, sz, "%s.%.*s", d, dec, "00000");
    else     snprintf(buf, sz, "%s", d);
}

const lv_font_t *ValueFit::pick(const char *text, lv_coord_t availW, lv_coord_t availH,
                                uint8_t mode) {
    const int pct = mode == VALUE_SIZE_LARGE ? 75 : mode == VALUE_SIZE_MEDIUM ? 50 : 100;
    const lv_coord_t w = (lv_coord_t)((int32_t)availW * pct / 100);
    const lv_coord_t h = (lv_coord_t)((int32_t)availH * pct / 100);
    for (int i = 0; i < RUNGS; i++) {
        const lv_font_t *f = rung(i);
        lv_coord_t dh, mid;
        digitBox(f, dh, mid);
        if (dh <= h && textW(text, f) <= w) return f;
    }
    return rung(RUNGS - 1);
}

const lv_font_t *ValueFit::smaller(const lv_font_t *a, const lv_font_t *b) {
    if (!a) return b;
    if (!b) return a;
    return rungOf(a) > rungOf(b) ? a : b;
}

bool ValueFit::overflows(const char *text, const lv_font_t *font, lv_coord_t availW) {
    return textW(text, font) > availW;
}

ValueFit::Box ValueFit::layoutCaption(lv_obj_t *label, lv_obj_t *unit,
                                      lv_coord_t cellW, lv_coord_t cellH) {
    // The caption grows with the card, so it stays readable beside the number.
    const lv_font_t *f = cellH >= UI_S(220) ? FONT_LARGE
                       : cellH >= UI_S(110) ? FONT_MED : FONT_SMALL;
    const lv_coord_t inset  = uiSz.cardPad + uiSz.cardBorderW;
    const lv_coord_t innerW = cellW - 2 * inset;
    const lv_coord_t innerH = cellH - 2 * inset;

    lv_obj_set_style_text_font(unit, f, 0);
    lv_obj_align(unit, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_coord_t labelW = innerW;
    const char *u = lv_label_get_text(unit);
    if (u && u[0]) labelW -= textW(u, f) + UI_S(6);
    if (labelW < innerW / 3) labelW = innerW / 3;

    lv_obj_set_style_text_font(label, f, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);     // a long name ends in "..."
    lv_obj_set_size(label, labelW, f->line_height);
    lv_obj_align(label, LV_ALIGN_TOP_LEFT, 0, 0);

    Box b;
    b.top = f->line_height + UI_S(2);
    b.w   = innerW;
    b.h   = innerH - b.top;
    return b;
}

ValueFit::Box ValueFit::layoutCaptionLarge(lv_obj_t *label, lv_obj_t *unit,
                                           lv_coord_t cellW, lv_coord_t cellH, bool bigUnit) {
    static const uint8_t px[] = { 40, 32, 24, 20, 16, 14 };
    constexpr int N = sizeof(px);
    const lv_coord_t inset  = uiSz.cardPad + uiSz.cardBorderW;
    const lv_coord_t innerW = cellW - 2 * inset, innerH = cellH - 2 * inset;
    const char *t = lv_label_get_text(label), *u = lv_label_get_text(unit);
    const bool hasUnit = u && u[0];
    const lv_coord_t gap = hasUnit ? UI_S(6) : 0;

    int i = cellH >= 180 ? 0 : cellH >= 130 ? 1 : cellH >= 100 ? 2 : cellH >= 80 ? 3 : 4;
    const lv_font_t *f, *fu;
    lv_coord_t unitW;
    for (;; i++) {
        f     = montserratBySize(px[i]);
        fu    = montserratBySize(px[bigUnit || i == N - 1 ? i : i + 1]);
        unitW = hasUnit ? textW(u, fu) : 0;
        if (i == N - 1 || textW(t, f) + gap + unitW <= innerW) break;
    }
    const lv_coord_t base = f->line_height - f->base_line;      // both on one baseline
    lv_obj_set_style_text_font(unit, fu, 0);
    lv_obj_align(unit, LV_ALIGN_TOP_RIGHT, 0, base - (fu->line_height - fu->base_line));
    lv_obj_set_style_text_font(label, f, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_size(label, LV_MAX(innerW - gap - unitW, innerW / 3), f->line_height);
    lv_obj_align(label, LV_ALIGN_TOP_LEFT, 0, 0);

    Box b;
    b.top = base + UI_S(2);      // digits may use the room below the baseline
    b.w   = innerW;
    b.h   = innerH - b.top;
    return b;
}

void ValueFit::place(lv_obj_t *value, const lv_font_t *font, const Box &box) {
    lv_coord_t h, mid;
    digitBox(font, h, mid);
    lv_obj_set_style_text_font(value, font, 0);
    lv_obj_align(value, LV_ALIGN_TOP_MID, 0, box.top + box.h / 2 - mid);
}
