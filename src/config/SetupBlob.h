#pragma once
// ============================================================================
// SetupBlob - settings the browser flasher writes along with the firmware.
//
// docs/flash.html asks for the WiFi network before flashing and puts it into
// one 4 KB flash sector: the LAST one of the coredump partition, 0xA0F000. The
// first start takes the settings over into config.json and erases the sector,
// so the password does not stay behind there. A core dump is written from the
// start of its partition and does not reach the last sector unless it is
// larger than 124 KB; one that is simply overwrites it.
//
//   0   8  "NPSETUP1"
//   8   4  length of the JSON, little endian
//  12   4  CRC-32 of the JSON (the zlib one), little endian
//  16   n  JSON, a part of config.json: {"wifi":{...},"signalk":{...}}
// ============================================================================
#include <stddef.h>
#include <stdint.h>

namespace SetupBlob {

constexpr uint32_t SECTOR = 4096;

enum class Kind : uint8_t { None, Ok, Damaged };
// Checks a whole sector. Ok: json points into it, len is its length.
Kind parse(const uint8_t *sector, const char *&json, size_t &len);

// Device only. Reads the sector and merges it into appConfig. True when
// settings were taken over; call done() once they are saved.
bool apply();
void done();        // erases the sector

} // namespace SetupBlob
