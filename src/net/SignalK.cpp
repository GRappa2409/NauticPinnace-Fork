#include "SignalK.h"
#include "SignalKMap.h"
#include "WsClient.h"
#include "../config/Config.h"
#include <Arduino.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_idf_version.h>
#include <esp_random.h>
#include <new>
#if ESP_IDF_VERSION_MAJOR >= 5
#include "freertos/idf_additions.h"   // xTaskCreatePinnedToCoreWithCaps
#endif

namespace {

// Memory. PSRAM is nearly full on the 1024x600 boards (main.cpp,
// np_psram_budget), so this is kept small: with a granular subscription the
// server sends one short message per value (under 500 bytes, up to ~1 KB with
// a long source name). A larger message is skipped, not fatal. The same block
// first holds the subscription (~2.7 KB with all slots in use).
constexpr size_t   MSG_BYTES       = 4096;      // the subscription must fit too
#if ESP_IDF_VERSION_MAJOR >= 5
constexpr uint32_t STACK_BYTES     = 8192;      // in PSRAM
#else
constexpr uint32_t STACK_BYTES     = 6144;      // 4-inch: internal RAM
#endif
constexpr uint32_t PING_MS         = 10000;     // the server answers with a pong ...
constexpr uint32_t DEAD_MS         = 25000;     // ... so this much silence is a dead link
constexpr uint32_t OPEN_TIMEOUT_MS = 8000;
constexpr uint32_t NO_DATA_MS      = 15000;

volatile uint8_t s_state = (uint8_t)SignalK::State::Off;
volatile int     s_http  = 0;
void setState(SignalK::State s) { s_state = (uint8_t)s; }

struct WifiTransport final : WsTransport {
    WiFiClient c;
    int read(uint8_t *buf, size_t n) override {
        const int a = c.available();
        if (a > 0) { const int r = c.read(buf, (size_t)a < n ? (size_t)a : n); return r > 0 ? r : -1; }
        return c.connected() ? 0 : -1;
    }
    bool write(const uint8_t *buf, size_t n) override { return c.write(buf, n) == n; }
    uint32_t random32() override { return esp_random(); }
};

bool networkUp() {
    return WiFi.status() == WL_CONNECTED || WiFi.softAPgetStationNum() > 0;
}

// One connection, from the TCP connect to its end. Returns true when it
// delivered values.
bool session(WifiTransport &t, WsClient &ws, char *buf) {
    const SignalKConfig &cfg = appConfig.cfg.sk;
    if (!t.c.connect(cfg.host, cfg.port, 5000)) { setState(SignalK::State::NoServer); return false; }
    t.c.setNoDelay(true);
    SignalKMap::connected();
    if (!ws.open(cfg.host, cfg.port, "/signalk/v1/stream?subscribe=none", cfg.token)) {
        setState(SignalK::State::NoServer);
        return false;
    }
    bool     open = false, any = false;
    uint32_t started = millis(), lastIn = started, lastPing = started, lastValue = started;
    uint32_t bytes = ws.bytesIn(), badJson = 0;
    for (;;) {
        const WsClient::Event e = ws.poll();
        const uint32_t now = millis();
        if (ws.bytesIn() != bytes) { bytes = ws.bytesIn(); lastIn = now; }
        switch (e) {
            case WsClient::Event::Open: {
                open = true;
                started = lastValue = now;
                const size_t n = SignalKMap::subscription(buf, MSG_BYTES);
                if (!n || !ws.sendText(buf, n)) return any;
                Serial.printf("[signalk] connected to %s:%u, subscription %u bytes\n",
                              cfg.host, (unsigned)cfg.port, (unsigned)n);
                break;
            }
            case WsClient::Event::Text: {
                const int used = SignalKMap::message(ws.text(), ws.length(), now);
                if (used > 0) { any = true; lastValue = now; setState(SignalK::State::Ok); }
                else if (used < 0 && badJson++ == 0)
                    Serial.println("[signalk] message not understood (JSON, or no memory)");
                break;
            }
            case WsClient::Event::Refused:
                s_http = ws.httpStatus();
                setState(SignalK::State::Refused);
                Serial.printf("[signalk] refused with HTTP %d%s\n", s_http,
                              s_http == 401 || s_http == 403 ? " - access token missing or invalid" : "");
                return any;
            case WsClient::Event::Closed:
            case WsClient::Event::ProtocolError:
                Serial.printf("[signalk] connection ended (%s)\n",
                              e == WsClient::Event::Closed ? "closed" : "protocol error");
                return any;
            case WsClient::Event::None:
                if (!open && now - started > OPEN_TIMEOUT_MS) return any;
                if (now - lastIn > DEAD_MS) { Serial.println("[signalk] server silent"); return any; }
                if (open && now - lastPing > PING_MS) {
                    lastPing = now;
                    if (!ws.ping()) return any;
                }
                if (open && now - lastValue > NO_DATA_MS) setState(SignalK::State::NoData);
                vTaskDelay(pdMS_TO_TICKS(20));
                break;
        }
    }
}

void task(void *) {
    // After the screens are built and WiFi has settled, as BshTide does - but
    // sooner: these are the boat's values.
    vTaskDelay(pdMS_TO_TICKS(3000));
    // From 4 KB up malloc goes to PSRAM on these boards.
    char *buf = (char *)malloc(MSG_BYTES);
    WifiTransport *t = new (std::nothrow) WifiTransport;
    WsClient *ws = (buf && t) ? new (std::nothrow) WsClient(*t, buf, MSG_BYTES) : nullptr;
    if (!ws) {
        Serial.println("[signalk] !!! no memory - Signal K is off until the next start");
        setState(SignalK::State::Off);
        vTaskDelete(nullptr);
        return;
    }
    uint32_t waitMs = 2000;
    for (;;) {
        if (!networkUp()) {
            setState(SignalK::State::NoWifi);
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        if (s_state != (uint8_t)SignalK::State::Refused && s_state != (uint8_t)SignalK::State::NoServer)
            setState(SignalK::State::Connecting);
        const bool good = session(*t, *ws, buf);
        t->c.stop();
        if (good) { waitMs = 2000; setState(SignalK::State::Connecting); }
        else if (s_state == (uint8_t)SignalK::State::Connecting) setState(SignalK::State::NoServer);
        static bool logged = false;
        if (!logged) {
            logged = true;
            Serial.printf("[signalk] stack low-water %u B, internal heap free %u B\n",
                          (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        }
        vTaskDelay(pdMS_TO_TICKS(waitMs));
        waitMs = waitMs < 15000 ? waitMs * 2 : 30000;
    }
}

} // namespace

SignalK::State SignalK::state() { return (State)s_state; }
int SignalK::httpStatus() { return s_http; }
const char *SignalK::stateKey() {
    switch (state()) {
        case State::NoWifi:     return "nowifi";
        case State::Connecting: return "connecting";
        case State::NoServer:   return "noserver";
        case State::Refused:    return "refused";
        case State::NoData:     return "nodata";
        case State::Ok:         return "ok";
        default:                return "off";
    }
}

void SignalK::begin() {
    if (!appConfig.cfg.sk.enabled) return;
    if (!appConfig.cfg.sk.host[0]) { Serial.println("[signalk] enabled, but no server address set"); return; }
    setState(State::Connecting);
#if ESP_IDF_VERSION_MAJOR >= 5
    // Stack in PSRAM, like the BSH task: this task never writes flash.
    if (xTaskCreatePinnedToCoreWithCaps(task, "SIGNALK", STACK_BYTES, nullptr, 2, nullptr, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) return;
#endif
    if (xTaskCreatePinnedToCore(task, "SIGNALK", STACK_BYTES, nullptr, 2, nullptr, 0) != pdPASS) {
        setState(State::Off);
        Serial.println("[signalk] !!! task not created (no memory)");
    }
}
