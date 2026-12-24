#pragma once
// ============================================================================
// SignalK - values from a Signal K server over WiFi.
//
// Device-only (the PC simulator leaves it out). One background task holds a
// WebSocket connection to the server's delta stream, subscribes to the paths
// this display can show (SignalKMap.cpp) and reconnects when it breaks.
// Plain ws:// in the local network - no TLS. The display only reads; it never
// sends a value to the server.
//
// Started once at boot when signalk.enabled is set; changing the settings
// restarts the display.
// ============================================================================
#include <stdint.h>

namespace SignalK {

void begin();

enum class State : uint8_t { Off, NoWifi, Connecting, NoServer, Refused, NoData, Ok };
State       state();
const char *stateKey();         // for GET /api/data: "off", "nowifi", ...
int         httpStatus();       // of the last refusal, e.g. 401

} // namespace SignalK
