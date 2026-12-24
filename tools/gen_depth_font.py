# gen_depth_font.py — generate an LVGL v8 font C file (4bpp, uncompressed)
# containing only the glyphs the Depth screen needs, at a large pixel size.
#
# The emitter lives in tools/lvgl_font.py and is shared with
# gen_latin_supplement.py.
#
# Usage: python gen_depth_font.py <ttf> <size_px> <out.c> <font_symbol> [--digits]
#
# --digits leaves out the unit letters. The data grid's sizes (64, 128, 160,
# 224 px) use it: they only ever show numbers.
#
# The bitmaps are packed (lvgl_font.pack_glyph). On the 7B and 5B read-only data
# is copied into PSRAM, which is full (tools/psram_budget.py): plain, these six
# fonts would take 290 KB there, packed they take 40 KB - less than the 110 KB
# the 96 and 192 px fonts alone used to.
import sys
from lvgl_font import emit_c

# Glyphs needed by DepthScreen: space, '-', '.', digits, unit letters m/f/t
CHARS = [' ', '-', '.', '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'f', 'm', 't']
DIGITS = [c for c in CHARS if c not in 'fmt']


def main():
    ttf, size, out, symbol = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]

    src, stats = emit_c(ttf, size, DIGITS if '--digits' in sys.argv[5:] else CHARS, symbol, "gen_depth_font.py",
                        packed=True)
    with open(out, "w", encoding="utf-8") as f:
        f.write(src)

    print("Wrote %s" % out)
    print("  glyphs=%(glyphs)d  bitmap_bytes=%(bitmap_bytes)d  line_height=%(line_height)d  "
          "base_line=%(base_line)d  ascender=%(ascender)d descender=%(descender)d" % stats)


main()
