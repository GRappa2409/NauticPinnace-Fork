#pragma once
// ============================================================================
// ValueFit - numbers as large as their cell allows.
//
// The data grids and the 1024x600 sidebar used to pick a value font from the
// cell's HEIGHT alone and stopped at Montserrat 48 px, so a grid with a single
// field showed the same small digits as one with nine. This helper measures:
// it takes the largest font whose digits fit the cell both ways, out of
// Montserrat 14..48 plus the digit fonts 64..224 px.
//
// The width is judged by a SAMPLE - the widest text the field normally shows
// (three digits for a course, two for a speed) - not by the current value, so
// the digits do not change size while the boat accelerates. A value that is
// wider than its sample all the same (a depth of 1000 m) shrinks the font at
// runtime, see overflows(); it stays small until the cell is rebuilt, which
// keeps a value on the edge from flickering between two sizes.
// ============================================================================
#include <lvgl.h>
#include <stddef.h>
#include <stdint.h>
#include "../config/ValueSize.h"

namespace ValueFit {

// The widest text the field normally shows, all zeros (the widest digit).
void sample(char *buf, size_t sz, const char *key, int decimals);

// Largest font for `text` in availW x availH, scaled by the mode. Only for
// numbers: the big fonts hold digits, '.', '-' and space.
const lv_font_t *pick(const char *text, lv_coord_t availW, lv_coord_t availH, uint8_t mode);
// The smaller of two fonts pick() returned - fields side by side look better
// in one size.
const lv_font_t *smaller(const lv_font_t *a, const lv_font_t *b);
bool overflows(const char *text, const lv_font_t *font, lv_coord_t availW);

// One cell: name top left, unit top right, the rest of the card for the
// number. Geometry only; the caller creates and owns the labels.
struct Box { lv_coord_t w, h, top; };     // room for the number, below `top`
Box  layoutCaption(lv_obj_t *label, lv_obj_t *unit, lv_coord_t cellW, lv_coord_t cellH);
// The same with a caption to be read from the helm, for the sidebar: up to
// 40 px, smaller where the name needs it. bigUnit: the unit says as much as
// the name (the side of a wind angle) and gets the same size.
Box  layoutCaptionLarge(lv_obj_t *label, lv_obj_t *unit, lv_coord_t cellW, lv_coord_t cellH,
                        bool bigUnit);
// Applies the font and centres the DIGITS (not the line box, whose descender
// space would push them up) in the box.
void place(lv_obj_t *value, const lv_font_t *font, const Box &box);

} // namespace ValueFit
