// ============================================================================
// sim_signalk_test.cpp - self-test of the Signal K client (--signalk-selftest).
//
// Runs the real WsClient and SignalKMap against canned bytes: framing
// (fragments, pings, oversized messages, refusals), units, the rule that an
// old reading is never shown as a current one, and the priority of the bus.
// Exit code = failed checks.
// ============================================================================
#include "../src/net/SignalKMap.h"
#include "../src/net/WsClient.h"
#include "../src/nmea/BusWatch.h"
#include "../src/nmea/DataModel.h"
#include "../src/config/Config.h"
#include "../src/config/SetupBlob.h"
#include <math.h>
#include <stdio.h>
#include <string>

static int s_failed;
static void check(bool ok, const char *what) {
    printf("[signalk-test] %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) s_failed++;
}
static bool near(float a, float b, float tol = 0.02f) { return fabsf(a - b) <= tol; }

struct FakeWire final : WsTransport {
    std::string in, out;
    size_t pos = 0, step = 7;           // small reads: every boundary gets hit
    bool eof = false;
    int read(uint8_t *b, size_t n) override {
        size_t k = in.size() - pos;
        if (!k) return eof ? -1 : 0;
        if (k > step) k = step;
        if (k > n) k = n;
        memcpy(b, in.data() + pos, k); pos += k;
        return (int)k;
    }
    bool write(const uint8_t *b, size_t n) override { out.append((const char *)b, n); return true; }
    uint32_t random32() override { return 0x01020304u; }
};
static std::string frame(uint8_t b0, const std::string &p) {
    std::string f(1, (char)b0);
    if (p.size() < 126) f += (char)p.size();
    else { f += (char)126; f += (char)(p.size() >> 8); f += (char)(p.size() & 255); }
    return f + p;
}
static const char *HTTP101 = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                             "Connection: Upgrade\r\n\r\n";

static void testWire() {
    static char buf[256];
    using E = WsClient::Event;
    {
        FakeWire w; WsClient c(w, buf, sizeof(buf));
        check(c.open("10.0.0.1", 3000, "/x", "tok"), "open sends the request");
        check(w.out.find("Host: 10.0.0.1:3000\r\n") != std::string::npos &&
              w.out.find("Authorization: Bearer tok\r\n") != std::string::npos, "host and token in the request");
        w.in = std::string(HTTP101) + frame(0x81, "hello") + frame(0x01, "ab") + frame(0x89, "pi") +
               frame(0x80, "cd") + frame(0x81, std::string(300, 'x')) + frame(0x81, "after") +
               frame(0x88, "\x03\xe8");
        check(c.poll() == E::Open, "101 accepted");
        check(c.poll() == E::Text && !strcmp(c.text(), "hello"), "text frame");
        w.out.clear();
        check(c.poll() == E::Text && !strcmp(c.text(), "abcd"), "fragments joined around a ping");
        check(w.out.size() == 8 && (uint8_t)w.out[0] == 0x8A && (uint8_t)w.out[1] == 0x82, "ping answered, masked");
        check(c.poll() == E::Text && !strcmp(c.text(), "after") && c.droppedMessages() == 1,
              "oversized message skipped, connection kept");
        check(c.poll() == E::Closed, "close frame");
    }
    {
        FakeWire w; WsClient c(w, buf, sizeof(buf));
        c.open("h", 1, "/", ""); w.in = "HTTP/1.1 401 Unauthorized\r\n\r\n";
        check(c.poll() == E::Refused && c.httpStatus() == 401, "401 reported");
    }
    {
        FakeWire w; WsClient c(w, buf, sizeof(buf));
        c.open("h", 1, "/", ""); w.in = std::string(HTTP101) + "\x81\x85" "1234" "hello";
        c.poll();
        check(c.poll() == E::ProtocolError, "masked server frame refused");
        FakeWire w2; WsClient c2(w2, buf, sizeof(buf));
        check(!c2.open("h\r\nX: y", 1, "/", ""), "line break in the host refused");
    }
}

static int delta(const char *path, const char *value, const char *ts, uint32_t now,
                 const char *src = "a.1", const char *ctx = "vessels.urn:x") {
    char j[512];
    snprintf(j, sizeof(j), "{\"context\":\"%s\",\"updates\":[{\"$source\":\"%s\",\"timestamp\":\"%s\","
             "\"values\":[{\"path\":\"%s\",\"value\":%s}]}]}", ctx, src, ts, path, value);
    return SignalKMap::message(j, strlen(j), now);
}
static void hello(const char *ts, uint32_t now) {
    char j[200];
    snprintf(j, sizeof(j), "{\"name\":\"signalk-server\",\"self\":\"vessels.urn:x\",\"timestamp\":\"%s\"}", ts);
    SignalKMap::connected();
    SignalKMap::message(j, strlen(j), now);
}

static void testMap() {
    AppConfig &c = appConfig.cfg;
    c.demoMode = false;
    c.calWindDampAppSpdS = c.calWindDampAppDirS = c.calWindDampTrueSpdS = c.calWindDampTrueDirS = 0;
    strlcpy(c.sk.slots[0].path, "electrical.batteries.house.voltage", sizeof(c.sk.slots[0].path));
    strlcpy(c.sk.slots[1].path, "navigation.attitude.roll", sizeof(c.sk.slots[1].path));
    c.sk.slots[1].conv = skConvFromKey("rad_deg");
    { auto lk = data.lock(); data.clearValues(); }

    static char sub[4096];
    for (int i = 2; i < SK_SLOTS; i++) { memset(c.sk.slots[i].path, 'p', 71); c.sk.slots[i].path[71] = 0; }
    const size_t n = SignalKMap::subscription(sub, sizeof(sub));
    JsonDocument doc;
    check(n && !deserializeJson(doc, sub, n), "longest subscription fits and is valid JSON");
    printf("[signalk-test]       %u bytes, %u paths\n", (unsigned)n, (unsigned)doc["subscribe"].size());
    check(SignalKMap::subscription(sub, 500) == 0, "a buffer too small is reported");
    for (int i = 2; i < SK_SLOTS; i++) c.sk.slots[i].path[0] = 0;

    const char *T = "2026-12-24T12:00:01.000Z";
    uint32_t t = 100000;
    hello("2026-12-24T12:00:00.000Z", t);
    check(delta("navigation.speedOverGround", "3.0", T, t + 1000) == 1 && near(data.sog, 5.83f), "SOG in knots");
    delta("navigation.courseOverGroundTrue", "-1.5707963", T, t + 1000);
    check(near(data.cog, 270.f), "COG wraps to 0..360");
    delta("navigation.position", "{\"latitude\":54.5,\"longitude\":10.25}", T, t + 1000);
    check(near(data.lat, 54.5f) && near(data.lon, 10.25f), "position");
    delta("environment.depth.belowTransducer", "4.2", T, t + 1000);
    check(near(data.depth, 4.2f), "depth");
    delta("environment.water.temperature", "288.15", T, t + 1000);
    check(near(data.waterTemp, 15.f), "Kelvin to Celsius");
    delta("propulsion.main.revolutions", "30", T, t + 1000);
    delta("propulsion.port.revolutions", "10", T, t + 1000);
    check(near(data.rpm, 1800.f), "engine: Hz to rpm, second engine ignored");
    delta("electrical.batteries.house.voltage", "12.7", T, t + 1000);
    check(near(data.batteryVoltage, 12.7f) && near(data.skVal[0], 12.7f), "battery, and the same path in a slot");
    delta("electrical.batteries.house.capacity.stateOfCharge", "0.85", T, t + 1000);
    check(near(data.batteries[0].soc, 85.f), "state of charge");
    delta("navigation.attitude", "{\"roll\":0.174533,\"pitch\":0,\"yaw\":null}", T, t + 1000);
    check(near(data.roll, 10.f) && near(data.skVal[1], 10.f), "heel, and roll picked out of the object for a slot");
    delta("tanks.fuel.0.currentLevel", "0.5", T, t + 1000);
    check(data.tankCount == 1 && near(data.tanks[0].level, 50.f), "tank level");
    delta("environment.wind.speedApparent", "10", T, t + 1000);
    delta("environment.wind.angleApparent", "-0.5235988", T, t + 1000);
    check(near(data.aws, 19.44f) && near(data.awa, -30.f), "apparent wind, port negative");
    const float before = data.sog;
    check(delta("navigation.speedOverGround", "null", T, t + 1100) == 0 && data.sog == before, "null writes nothing");
    check(delta("navigation.speedOverGround", "9", T, t + 1100, "a.1", "vessels.urn:other") == 0 && data.sog == before,
          "another vessel is ignored");
    check(SignalKMap::message("{broken", 7, t) == -1, "broken JSON reported");

    // Replayed old value.
    { auto lk = data.lock(); data.clearValues(); }
    hello("2026-12-24T12:00:00.000Z", t);
    check(delta("environment.depth.belowTransducer", "2.0", "2026-12-23T18:00:00.000Z", t + 50) == 0 && isnan(data.depth),
          "yesterday's depth is not shown after connecting");
    check(delta("environment.depth.belowTransducer", "2.0", "2026-12-23T18:00:00.000Z", t + 900) == 0 && isnan(data.depth),
          "nor when it is repeated");
    // A server clock that is years off, against GPS time in the readings.
    hello("1970-01-01T00:01:00.000Z", t);
    delta("navigation.speedOverGround", "1", "2026-12-24T12:00:01.000Z", t + 100);
    check(isnan(data.sog), "wrong server clock: first reading held back");
    delta("navigation.speedOverGround", "1", "2026-12-24T12:00:02.000Z", t + 1100);
    check(near(data.sog, 1.94f), "... the next one is taken");

    // Ageing and bus priority.
    { auto lk = data.lock(); BusWatch::tick(data, t + 1200); check(!isnan(data.sog), "fresh value stays");
      BusWatch::tick(data, t + 12000); }
    check(isnan(data.sog), "blank 10 s after the last reading");
    t += 20000;
    hello("2026-12-24T12:00:00.000Z", t);
    { auto lk = data.lock(); data.sog = 7.f; data.lastSogRx = t; }      // the bus speaks
    delta("navigation.speedOverGround", "1", "2026-12-24T12:00:01.000Z", t + 1000);
    check(data.sog == 7.f, "the bus wins while it delivers");
    delta("navigation.speedOverGround", "1", "2026-12-24T12:00:06.000Z", t + 6000);
    check(near(data.sog, 1.94f), "Signal K takes over 5 s after the bus went quiet");
}

// The settings sector of the browser flasher: `file` is one written by
// docs/flash.html, so both sides are checked against each other.
static void testSetupBlob(const char *file) {
    static uint8_t s[SetupBlob::SECTOR];
    const char *json = nullptr;
    size_t len = 0;
    memset(s, 0xFF, sizeof(s));
    check(SetupBlob::parse(s, json, len) == SetupBlob::Kind::None, "setup sector: erased flash is none");
    // {"a":1} with the CRC zlib gives for it
    static const uint8_t K[] = { 'N','P','S','E','T','U','P','1', 7,0,0,0, 0xAF,0xAC,0x1B,0x56, '{','"','a','"',':','1','}' };
    memcpy(s, K, sizeof(K));
    check(SetupBlob::parse(s, json, len) == SetupBlob::Kind::Ok && len == 7, "setup sector: accepted");
    s[18] ^= 1;
    check(SetupBlob::parse(s, json, len) == SetupBlob::Kind::Damaged, "setup sector: damage noticed");
    if (!file) return;
    FILE *f = fopen(file, "rb");
    const bool rd = f && fread(s, 1, sizeof(s), f) == sizeof(s);
    if (f) fclose(f);
    check(rd && SetupBlob::parse(s, json, len) == SetupBlob::Kind::Ok, "setup sector from the flasher page");
    String j;
    j.append(json ? json : "", len);
    const int br = appConfig.cfg.brightness;
    check(appConfig.fromJson(j) && appConfig.cfg.wifiEnabled && !appConfig.cfg.apMode &&
          appConfig.cfg.brightness == br, "its settings merged, the rest untouched");
    printf("[signalk-test]       ssid '%s', password %u characters, signalk %s:%u %s\n", appConfig.cfg.wifiSsid,
           (unsigned)strlen(appConfig.cfg.wifiPassword), appConfig.cfg.sk.host, (unsigned)appConfig.cfg.sk.port,
           appConfig.cfg.sk.enabled ? "on" : "off");
}

int simSignalKSelfTest(const char *setupFile) {
    testSetupBlob(setupFile);
    testWire();
    testMap();
    printf("[signalk-test] %s (%d failed)\n", s_failed ? "FAILED" : "passed", s_failed);
    return s_failed;
}
