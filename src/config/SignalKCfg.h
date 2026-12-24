#pragma once
// Settings of the Signal K client (net/SignalK.h), JSON group "signalk".
#include <stdint.h>

#define SK_SLOTS 8      // freely chosen paths, grid keys "sk1".."sk8"

struct SignalKSlot {
    char    path[72] = "";      // e.g. "electrical.batteries.house.voltage"
    uint8_t conv     = 0;       // index into the unit table, SignalKMap.cpp
};

struct SignalKConfig {
    bool     enabled   = false;
    char     host[64]  = "";    // IP address or name
    uint16_t port      = 3000;
    // Access token, only for a server that does not allow read access without
    // a login. Stored in clear text like the WiFi password, and like it part
    // of GET /api/config and of an export.
    char     token[384] = "";
    // Which depth feeds the depth value: 0 = belowTransducer (the calibration
    // offset applies, as on the bus), 1 = belowKeel, 2 = belowSurface.
    uint8_t  depthRef  = 0;
    SignalKSlot slots[SK_SLOTS];
};

// Unit conversion of a slot, by its key in config.json ("none", "ms_kn", ...).
const char *skConvKey(uint8_t conv);
uint8_t     skConvFromKey(const char *key);     // unknown: 0 = none
