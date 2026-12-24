#pragma once
#include <stdint.h>

// How large, per data grid and for the sidebar ("size" in config.json).
enum : uint8_t {
    VALUE_SIZE_AUTO    = 0,   // "auto":    fill the cell
    VALUE_SIZE_LARGE   = 1,   // "large":   75 % of that
    VALUE_SIZE_MEDIUM  = 2,   // "medium":  50 %
    VALUE_SIZE_CLASSIC = 3,   // "classic": exactly the layout of the original firmware
};
const char *valueSizeKey(uint8_t mode);
uint8_t     valueSizeFromKey(const char *key, uint8_t fallback);   // ValueFit.cpp
