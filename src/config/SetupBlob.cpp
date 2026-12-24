#include "SetupBlob.h"
#include <string.h>

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

SetupBlob::Kind SetupBlob::parse(const uint8_t *s, const char *&json, size_t &len) {
    if (memcmp(s, "NPSETUP1", 8) != 0) return Kind::None;
    len = le32(s + 8);
    if (len == 0 || len > SECTOR - 16 || crc32(s + 16, len) != le32(s + 12)) return Kind::Damaged;
    json = (const char *)s + 16;
    return Kind::Ok;
}

#if !defined(SIMULATOR)
#include "Config.h"
#include <esp_partition.h>
#include <stdlib.h>

static const esp_partition_t *part() {
    const esp_partition_t *p = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, nullptr);
    return p && p->size >= 2 * SetupBlob::SECTOR ? p : nullptr;
}

bool SetupBlob::apply() {
    const esp_partition_t *p = part();
    if (!p) return false;
    const size_t at = p->size - SECTOR;
    // Through a bounce buffer on the stack: flash functions never get a PSRAM
    // pointer in this firmware (docs/N2K-UPDATE.md, 9.1).
    uint8_t piece[256];
    if (esp_partition_read(p, at, piece, 8) != ESP_OK || memcmp(piece, "NPSETUP1", 8) != 0) return false;
    uint8_t *buf = (uint8_t *)malloc(SECTOR);
    if (!buf) return false;                       // still there at the next start
    bool ok = true;
    for (size_t i = 0; ok && i < SECTOR; i += sizeof(piece)) {
        ok = esp_partition_read(p, at + i, piece, sizeof(piece)) == ESP_OK;
        memcpy(buf + i, piece, sizeof(piece));
    }
    const char *json = nullptr;
    size_t len = 0;
    const Kind k = ok ? parse(buf, json, len) : Kind::None;
    bool taken = false;
    if (k == Kind::Ok) {
        String s;
        s.concat(json, len);
        taken = appConfig.fromJson(s);
    }
    memset(buf, 0, SECTOR);
    free(buf);
    if (taken) Serial.println("[setup] settings from the browser flasher taken over");
    else if (ok) {
        Serial.println("[setup] settings from the browser flasher are damaged - dropped");
        done();
    }
    return taken;
}

void SetupBlob::done() {
    const esp_partition_t *p = part();
    if (p) esp_partition_erase_range(p, p->size - SECTOR, SECTOR);
}
#endif
