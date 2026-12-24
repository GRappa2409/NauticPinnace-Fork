#pragma once
// ============================================================================
// SignalKMap - Signal K delta messages into the DataModel.
//
// The network half is SignalK.cpp; this half has no WiFi in it, so the PC test
// (sim/test_signalk.cpp) runs the very same code.
//
// Rules:
//  * The NMEA 2000 bus comes first. A value the bus has delivered within the
//    last 5 s is left alone, so both can be connected: Signal K fills in what
//    the bus does not have, and takes over when it goes quiet.
//  * Values age exactly like bus values: every one is stamped, and BusWatch
//    blanks it 10 s (slow ones 30 s) after the last reading.
//  * An OLD reading is not shown as a current one. On every subscription the
//    server first replays the last value it knows for each path, however old
//    that is - a depth from yesterday, say. See fresh() in the .cpp.
//  * The sensor calibration of the web interface applies as it does to bus
//    values, because the sensors behind them are the same.
//  * Not taken from Signal K: AIS, autopilot, stereo, cross-track error, time.
// ============================================================================
#include <stddef.h>
#include <stdint.h>

namespace SignalKMap {

// Forget everything about the previous connection.
void connected();

// The subscribe message for the current configuration. Returns its length, 0
// when it does not fit.
size_t subscription(char *out, size_t size);

// One text message from the server. Returns how many values were used, or -1
// when it was not valid JSON. Takes data.lock() itself.
int message(const char *json, size_t len, uint32_t nowMs);

struct Stats {
    uint32_t values  = 0;     // used since the start
    uint32_t stale   = 0;     // refused: too old
    bool     hello   = false; // this connection has said hello
};
const Stats &stats();

} // namespace SignalKMap
