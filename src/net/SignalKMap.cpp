#include "SignalKMap.h"
#include "../config/Config.h"
#include "../nmea/DataModel.h"
#include "../nmea/BusWatch.h"
#include "../nmea/WindPipeline.h"
#include <ArduinoJson.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(SIMULATOR)
#include <esp_idf_version.h>
#include <esp_heap_caps.h>
#endif

// ── Unit conversions of the free slots ───────────────────────────────────────
// Signal K is SI throughout. The keys are what config.json and the web page use.
static const struct { const char *key; float mul, add; } CONV[] = {
    { "none",      1.f,          0.f },
    { "ms_kn",     3600.f / 1852.f, 0.f },
    { "ms_kmh",    3.6f,         0.f },
    { "rad_deg",   57.2957795f,  0.f },
    { "k_c",       1.f,          -273.15f },
    { "pa_hpa",    0.01f,        0.f },
    { "pa_bar",    1e-5f,        0.f },
    { "ratio_pct", 100.f,        0.f },
    { "m_nm",      1.f / 1852.f, 0.f },
    { "m3_l",      1000.f,       0.f },
    { "m3s_lh",    3.6e6f,       0.f },
    { "s_h",       1.f / 3600.f, 0.f },
    { "s_min",     1.f / 60.f,   0.f },
    { "hz_rpm",    60.f,         0.f },
};
static constexpr uint8_t CONV_N = sizeof(CONV) / sizeof(CONV[0]);
const char *skConvKey(uint8_t c) { return CONV[c < CONV_N ? c : 0].key; }
uint8_t skConvFromKey(const char *key) {
    if (key) for (uint8_t i = 0; i < CONV_N; i++) if (strcmp(key, CONV[i].key) == 0) return i;
    return 0;
}

namespace {

constexpr float MS_KN = 3600.f / 1852.f;
constexpr float DEG   = 57.2957795f;

// JSON memory: PSRAM on the 1024x600 boards, plain malloc on the 4-inch - the
// same split, for the same reasons, as in Config.cpp and BshTide.cpp.
#if !defined(SIMULATOR) && ESP_IDF_VERSION_MAJOR >= 5
struct SkAllocator final : ArduinoJson::Allocator {
    void *allocate(size_t n) override { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
    void deallocate(void *p) override { heap_caps_free(p); }
    void *reallocate(void *p, size_t n) override {
        return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
};
SkAllocator s_alloc;
#define SK_JSON_DOC(name) JsonDocument name(&s_alloc)
#else
#define SK_JSON_DOC(name) JsonDocument name
#endif

SignalKMap::Stats s_stats;

float norm360(float d) { d = fmodf(d, 360.f); return d < 0.f ? d + 360.f : d; }
float norm180(float d) { d = norm360(d); return d > 180.f ? d - 360.f : d; }

// ── How old is a reading? ────────────────────────────────────────────────────

// "2026-12-24T12:00:00.123Z" as ms since 1970; 0 = not a time.
int64_t parseIso(const char *s) {
    int Y, M, D, h, m, sec;
    if (!s || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &Y, &M, &D, &h, &m, &sec) != 6) return 0;
    if (Y < 1970 || M < 1 || M > 12) return 0;
    int ms = 0;
    if (const char *p = strchr(s, '.')) {
        int scale = 100;
        for (p++; *p >= '0' && *p <= '9' && scale; p++, scale /= 10) ms += (*p - '0') * scale;
    }
    // Days from the civil date (H. Hinnant's algorithm).
    const int y = Y - (M <= 2);
    const int era = y / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (M + (M > 2 ? -3 : 9)) + 2) / 5 + D - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = (int64_t)era * 146097 + doe - 719468;
    return (days * 86400 + h * 3600 + m * 60 + sec) * 1000 + ms;
}

int64_t  s_helloTime;              // the server's clock in its hello ...
uint32_t s_helloMs;                // ... and ours at that moment
char     s_self[80];               // "vessels.urn:..." of the own vessel

// One entry per path and source of this connection.
struct Seen { uint32_t id; uint32_t ts; };
constexpr int SEEN_N = 128;
Seen s_seen[SEEN_N];
int  s_seenCount;

uint32_t hash(const char *s, uint32_t h) {
    if (s) for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

// Is this reading current? Yes when its timestamp is within maxAgeMs of the
// server's clock (hello plus the time since). That alone would lock out a boat
// whose server clock is wrong - a Raspberry Pi without a clock chip, while GPS
// sentences bring their own correct time - so there is a second way in: the
// timestamp has MOVED since the last message for the same path and source. A
// replayed value does not move; a live sensor does, from its second reading on.
bool fresh(const char *path, const char *source, int64_t ts, uint32_t nowMs, uint32_t maxAgeMs) {
    if (!ts) return true;                       // nothing to judge by: a sender without times
    const uint32_t id = hash(source, hash(path, 2166136261u));
    bool moved = false, found = false;
    for (int i = 0; i < s_seenCount && !found; i++)
        if (s_seen[i].id == id) {
            found = true;
            moved = s_seen[i].ts != (uint32_t)ts;
            s_seen[i].ts = (uint32_t)ts;
        }
    if (!found && s_seenCount < SEEN_N) s_seen[s_seenCount++] = { id, (uint32_t)ts };
    if (moved) return true;
    if (!s_helloTime) return false;
    const int64_t age = s_helloTime + (int64_t)(uint32_t)(nowMs - s_helloMs) - ts;
    return age < (int64_t)maxAgeMs && age > -(int64_t)maxAgeMs;
}

// ── Bus before Signal K ──────────────────────────────────────────────────────
// Every value in the model carries the time it arrived. `own` remembers the
// stamp WE wrote: a different one that is still recent came from the bus.
constexpr uint32_t BUS_OWNS_MS = 5000;
bool mayWrite(uint32_t stamp, uint32_t own, uint32_t now) {
    return stamp == 0 || stamp == own || !BusWatch::fresh(stamp, now, BUS_OWNS_MS);
}
// Same, and stamps it.
bool take(uint32_t &stamp, uint32_t &own, uint32_t now) {
    if (!mayWrite(stamp, own, now)) return false;
    stamp = own = now;
    return true;
}

struct Own {
    uint32_t pos, sog, cog, hdg, stw, var, wind, depth, rudder, att, yaw, rot, heave,
             rpm, oil, coolant, fuel, hours, batt, air, water, hum, press, log, nav;
    uint32_t tank[DataModel::MAX_TANKS], bat[DataModel::MAX_BATT], batSoc[DataModel::MAX_BATT];
} s_own;

// Wind comes as separate values; the pipeline wants speed and angle together.
struct WindIn { float v = NAN; uint32_t at = 0; bool isNew = false; };
WindIn s_aws, s_awa, s_tws, s_twa, s_twd;
uint32_t s_trueHdgAt;                       // headingTrue beats headingMagnetic
char     s_engine[24];                      // the one engine shown ...
uint32_t s_engineAt;                        // ... and when it was last heard

// Signal K names batteries and tanks freely ("house", "0", "starboard"), the
// model numbers them. A plain number keeps its value; a name gets the lowest
// number not taken yet, in the order of arrival, and keeps it until restart.
struct Named { char name[24]; uint8_t inst; uint8_t kind; };
Named s_named[DataModel::MAX_TANKS + DataModel::MAX_BATT];
int   s_namedCount;
int instanceOf(const char *name, size_t len, uint8_t kind) {
    if (!len || len >= sizeof(Named::name)) return -1;
    for (int i = 0; i < s_namedCount; i++)
        if (s_named[i].kind == kind && strlen(s_named[i].name) == len &&
            !strncmp(s_named[i].name, name, len)) return s_named[i].inst;
    if (s_namedCount >= (int)(sizeof(s_named) / sizeof(s_named[0]))) return -1;
    auto taken = [&](int n) {
        for (int i = 0; i < s_namedCount; i++)
            if (s_named[i].kind == kind && s_named[i].inst == n) return true;
        return false;
    };
    int inst = -1;
    bool digits = len <= 3;
    for (size_t i = 0; i < len; i++) digits = digits && name[i] >= '0' && name[i] <= '9';
    if (digits) { inst = atoi(name); if (inst > 252 || taken(inst)) inst = -1; }
    for (int n = 0; inst < 0 && n < 32; n++) if (!taken(n)) inst = n;
    if (inst < 0) return -1;
    Named &e = s_named[s_namedCount++];
    memcpy(e.name, name, len); e.name[len] = 0;
    e.inst = (uint8_t)inst; e.kind = kind;
    return inst;
}

// ── What is subscribed ───────────────────────────────────────────────────────
struct Sub { const char *path; uint16_t minMs; };
const Sub SUBS[] = {
    { "navigation.position", 1000 },          { "navigation.speedOverGround", 500 },
    { "navigation.courseOverGroundTrue", 500 }, { "navigation.speedThroughWater", 500 },
    { "navigation.headingTrue", 500 },        { "navigation.headingMagnetic", 500 },
    { "navigation.magneticVariation", 5000 }, { "navigation.attitude", 500 },
    { "navigation.rateOfTurn", 500 },         { "navigation.log", 5000 },
    { "navigation.trip.log", 5000 },
    { "navigation.course.calcValues.*", 1000 },
    { "navigation.courseRhumbline.nextPoint.*", 1000 },
    { "navigation.courseGreatCircle.nextPoint.*", 1000 },
    { "environment.wind.*", 500 },            { "environment.heave", 500 },
    { "environment.water.temperature", 5000 }, { "environment.outside.temperature", 5000 },
    { "environment.outside.relativeHumidity", 5000 }, { "environment.outside.humidity", 5000 },
    { "environment.outside.pressure", 5000 }, { "steering.rudderAngle", 500 },
    { "propulsion.*", 1000 },
    { "electrical.batteries.*.voltage", 2000 }, { "electrical.batteries.*.current", 2000 },
    { "electrical.batteries.*.temperature", 5000 },
    { "electrical.batteries.*.capacity.stateOfCharge", 5000 },
    { "electrical.batteries.*.capacity.timeRemaining", 5000 },
    { "tanks.*.currentLevel", 5000 },         { "tanks.*.capacity", 5000 },
};
const char *const DEPTH_PATH[3] = {
    "environment.depth.belowTransducer", "environment.depth.belowKeel",
    "environment.depth.belowSurface",
};

// position and attitude arrive as one object; a slot may name a part of it.
const char *const OBJECTS[] = { "navigation.position", "navigation.attitude" };
size_t parentLen(const char *path) {
    for (const char *o : OBJECTS) {
        const size_t n = strlen(o);
        if (!strncmp(path, o, n) && path[n] == '.') return n;
    }
    return 0;
}

bool asNumber(JsonVariantConst v, float &out) {
    if (v.is<bool>()) { out = v.as<bool>() ? 1.f : 0.f; return true; }
    if (!v.is<double>()) return false;
    out = (float)v.as<double>();
    return isfinite(out);
}

const char *after(const char *path, const char *prefix) {
    const size_t n = strlen(prefix);
    return strncmp(path, prefix, n) == 0 ? path + n : nullptr;
}

// ── One value ────────────────────────────────────────────────────────────────
// data.lock() held. Returns true when the value was used.
bool apply(const char *path, JsonVariantConst val, const char *src, int64_t ts, uint32_t now) {
    const AppConfig &c = appConfig.cfg;
    DataModel &d = data;
    const uint32_t V = BusWatch::VALUE_STALE_MS, S = BusWatch::SLOW_STALE_MS;
    auto ok = [&](uint32_t maxAge) {
        if (fresh(path, src, ts, now, maxAge)) return true;
        s_stats.stale++;
        return false;
    };
    const char *p;
    float f = NAN;

    if (!strcmp(path, "navigation.position")) {
        float la, lo;
        if (!asNumber(val["latitude"], la) || !asNumber(val["longitude"], lo)) return false;
        if (!ok(V) || !take(d.lastGpsUpdate, s_own.pos, now)) return false;
        d.lat = d.lastKnownLat = la;
        d.lon = d.lastKnownLon = lo;
        return true;
    }
    if (!strcmp(path, "navigation.attitude")) {
        float r, pi, y;
        const bool hasR = asNumber(val["roll"], r), hasP = asNumber(val["pitch"], pi),
                   hasY = asNumber(val["yaw"], y);
        if (!(hasR || hasP || hasY) || !ok(V)) return false;
        bool used = false;
        if ((hasR || hasP) && take(d.lastAttitudeUpdate, s_own.att, now)) {
            if (hasR) d.roll  = r  * DEG - c.calRollZeroDeg;
            if (hasP) d.pitch = pi * DEG - c.calPitchZeroDeg;
            used = true;
        }
        if (hasY && take(d.lastYawUpdate, s_own.yaw, now)) { d.yaw = norm360(y * DEG); used = true; }
        return used;
    }
    // Everything else is a number. null means "no reading": nothing is written
    // and the old value ages out.
    if (!asNumber(val, f)) return false;

    if ((p = after(path, "navigation."))) {
        if (!strcmp(p, "speedOverGround")) {
            if (!ok(V) || !take(d.lastSogRx, s_own.sog, now)) return false;
            d.sog = f * MS_KN; d.lastSogUpdate = now;
        } else if (!strcmp(p, "courseOverGroundTrue")) {
            if (!ok(V) || !take(d.lastCogRx, s_own.cog, now)) return false;
            d.cog = norm360(f * DEG); d.cogMagnetic = false; d.lastCogUpdate = now;
        } else if (!strcmp(p, "headingTrue") || !strcmp(p, "headingMagnetic")) {
            const bool mag = p[7] == 'M';
            if (!ok(V)) return false;
            if (mag && BusWatch::fresh(s_trueHdgAt, now, BUS_OWNS_MS)) return false;
            if (!take(d.lastHdgRx, s_own.hdg, now)) return false;
            if (!mag) s_trueHdgAt = now;
            d.hdg = norm360(f * DEG + c.calHdgOffsetDeg);
            d.hdgMagnetic = mag; d.hdgDeviation = NAN; d.lastHdgUpdate = now;
        } else if (!strcmp(p, "speedThroughWater")) {
            if (!ok(V) || !take(d.lastStwRx, s_own.stw, now)) return false;
            d.stw = f * MS_KN * (c.calStwFactorPct / 100.f); d.lastStwUpdate = now;
        } else if (!strcmp(p, "magneticVariation")) {
            if (!ok(BusWatch::VARIATION_STALE_MS) || !take(d.lastVariationUpdate, s_own.var, now)) return false;
            d.variation = f * DEG;
        } else if (!strcmp(p, "rateOfTurn")) {
            if (!ok(V) || !take(d.lastRotUpdate, s_own.rot, now)) return false;
            d.rateOfTurn = f * DEG * 60.f;
        } else if (!strcmp(p, "log") || !strcmp(p, "trip.log")) {
            if (!ok(S) || !take(d.lastLogUpdate, s_own.log, now)) return false;
            (p[0] == 'l' ? d.logDistance : d.tripDistance) = f / 1852.f;
        } else {
            const char *q;
            if (!(q = after(p, "course.calcValues.")) && !(q = after(p, "courseRhumbline.nextPoint.")) &&
                !(q = after(p, "courseGreatCircle.nextPoint."))) return false;
            float *dst = !strcmp(q, "distance") ? &d.navDtw : !strcmp(q, "bearingTrue") ? &d.navBtw
                       : !strcmp(q, "velocityMadeGood") ? &d.navVmc : nullptr;
            // Cross-track error is left out on purpose: Signal K counts it
            // negative when the boat is left of the track, the bus side of
            // this firmware reads it the other way round, and servers pass bus
            // values through unchanged. "Steer left" must not be a guess.
            if (!dst || !ok(V) || !take(d.lastNavUpdate, s_own.nav, now)) return false;
            *dst = dst == &d.navDtw ? f / 1852.f : dst == &d.navBtw ? norm360(f * DEG) : f * MS_KN;
            d.navActive = true;
        }
        return true;
    }
    if ((p = after(path, "environment."))) {
        const char *q;
        if ((q = after(p, "wind."))) {
            WindIn *w = !strcmp(q, "speedApparent") ? &s_aws : !strcmp(q, "angleApparent") ? &s_awa
                      : !strcmp(q, "speedTrue") ? &s_tws : !strcmp(q, "angleTrueWater") ? &s_twa
                      : !strcmp(q, "directionTrue") ? &s_twd : nullptr;
            if (!w || !ok(WindCalc::FRESH_MS)) return false;
            w->v = (w == &s_aws || w == &s_tws) ? f * MS_KN : f * DEG;
            w->at = now; w->isNew = true;       // handed over by flushWind()
            return true;
        }
        if (!strcmp(path, DEPTH_PATH[c.sk.depthRef < 3 ? c.sk.depthRef : 0])) {
            if (!ok(V) || !take(d.lastDepthUpdate, s_own.depth, now)) return false;
            const float dep = f + (c.sk.depthRef == 0 ? c.calDepthOffsetM : 0.f);
            d.depth = dep < 0.f ? 0.f : dep;
            d.pushDepthSample(d.depth);
        } else if (!strcmp(p, "heave")) {
            if (!ok(V) || !take(d.lastHeaveUpdate, s_own.heave, now)) return false;
            d.heave = f; d.pushHeaveSample(f, now);
        } else if (!strcmp(p, "water.temperature")) {
            if (!ok(S) || !take(d.lastWaterTempUpdate, s_own.water, now)) return false;
            d.waterTemp = f - 273.15f + c.calWaterTempOffC;
        } else if (!strcmp(p, "outside.temperature")) {
            if (!ok(S) || !take(d.lastAirTempUpdate, s_own.air, now)) return false;
            d.airTemp = f - 273.15f;
        } else if (!strcmp(p, "outside.relativeHumidity") || !strcmp(p, "outside.humidity")) {
            if (!ok(S) || !take(d.lastHumidityUpdate, s_own.hum, now)) return false;
            d.humidity = f * 100.f;
        } else if (!strcmp(p, "outside.pressure")) {
            if (!ok(S) || !take(d.lastPressureUpdate, s_own.press, now)) return false;
            d.pressure = f / 100.f + c.calPressureOffHpa;
            d.pushPressureSample(d.pressure, now);
        } else return false;
        return true;
    }
    if (!strcmp(path, "steering.rudderAngle")) {
        if (!ok(V) || !take(d.lastRudderUpdate, s_own.rudder, now)) return false;
        const float a = f * DEG - c.calRudderZeroDeg;
        d.rudderAngle = c.calRudderInvert ? -a : a;
        return true;
    }
    if ((p = after(path, "propulsion."))) {
        const char *dot = strchr(p, '.');
        if (!dot || dot == p || (size_t)(dot - p) >= sizeof(s_engine)) return false;
        const char *q = dot + 1;
        const int what = !strcmp(q, "revolutions") ? 1 : !strcmp(q, "oilPressure") ? 2
                       : !strcmp(q, "coolantTemperature") ? 3 : !strcmp(q, "fuel.rate") ? 4
                       : !strcmp(q, "runTime") ? 5 : 0;
        if (!what || !ok(V)) return false;
        // The display knows one engine: the first one heard, until it has been
        // silent for as long as its values stay up.
        const bool same = strlen(s_engine) == (size_t)(dot - p) && !strncmp(s_engine, p, dot - p);
        if (!same) {
            if (s_engine[0] && BusWatch::fresh(s_engineAt, now, V)) return false;
            memcpy(s_engine, p, dot - p); s_engine[dot - p] = 0;
        }
        s_engineAt = now;
        switch (what) {
            case 1: if (!take(d.lastEngineUpdate, s_own.rpm, now)) return false;
                    d.rpm = f * 60.f; break;
            case 2: if (!take(d.lastOilUpdate, s_own.oil, now)) return false;
                    d.oilPressure = f / 100.f; break;
            case 3: if (!take(d.lastCoolantUpdate, s_own.coolant, now)) return false;
                    d.coolantTemp = f - 273.15f; break;
            case 4: if (!take(d.lastFuelFlowUpdate, s_own.fuel, now)) return false;
                    d.fuelFlow = f * 3.6e6f; break;
            case 5: if (!take(d.lastEngineHoursUpdate, s_own.hours, now)) return false;
                    d.engineHours = f / 3600.f; break;
        }
        return true;
    }
    if ((p = after(path, "electrical.batteries."))) {
        const char *dot = strchr(p, '.');
        if (!dot) return false;
        const char *q = dot + 1;
        const int what = !strcmp(q, "voltage") ? 1 : !strcmp(q, "current") ? 2
                       : !strcmp(q, "temperature") ? 3 : !strcmp(q, "capacity.stateOfCharge") ? 4
                       : !strcmp(q, "capacity.timeRemaining") ? 5 : 0;
        if (!what || !ok(S)) return false;
        const int inst = instanceOf(p, dot - p, 1);
        BatteryBank *b = inst < 0 ? nullptr : d.findOrCreateBattery((uint8_t)inst);
        if (!b) return false;
        const int i = (int)(b - d.batteries);
        if (what >= 4) {
            if (!take(b->lastStatusUpdate, s_own.batSoc[i], now)) return false;
            if (what == 4) b->soc = f * 100.f; else b->timeRemMin = f / 60.f;
            return true;
        }
        if (what == 3) {
            if (!mayWrite(b->lastUpdate, s_own.bat[i], now)) return false;
            b->temperature = f - 273.15f;       // stamps nothing, as on the bus
            return true;
        }
        if (!take(b->lastUpdate, s_own.bat[i], now)) return false;
        (what == 1 ? b->voltage : b->current) = f;
        if (inst == 0 && take(d.lastBattUpdate, s_own.batt, now))
            (what == 1 ? d.batteryVoltage : d.batteryCurrent) = f;
        return true;
    }
    if ((p = after(path, "tanks."))) {
        // tanks.<type>.<id>.<value>; numbers as in the N2K fluid types.
        static const struct { const char *name; uint8_t ft; } T[] = {
            { "fuel.", 0 }, { "freshWater.", 1 }, { "wasteWater.", 2 }, { "greyWater.", 2 },
            { "liveWell.", 3 }, { "lubrication.", 4 }, { "blackWater.", 5 },
        };
        for (const auto &t : T) {
            const char *id = after(p, t.name);
            if (!id) continue;
            const char *dot = strchr(id, '.');
            const bool level = dot && !strcmp(dot, ".currentLevel");
            if (!level && !(dot && !strcmp(dot, ".capacity"))) return false;
            if (level && !ok(S)) return false;  // a capacity does not go stale
            const int inst = instanceOf(id, dot - id, (uint8_t)(10 + t.ft));
            TankInfo *tk = inst < 0 ? nullptr : d.findOrCreateTank((uint8_t)inst, t.ft);
            if (!tk) return false;
            if (!level) { tk->capacity = f * 1000.f; return true; }
            if (!take(tk->lastUpdate, s_own.tank[tk - d.tanks], now)) return false;
            tk->level = f * 100.f;
            return true;
        }
    }
    return false;
}

bool applySlots(const char *path, JsonVariantConst val, const char *src, int64_t ts, uint32_t now) {
    bool used = false;
    for (int i = 0; i < SK_SLOTS; i++) {
        const SignalKSlot &s = appConfig.cfg.sk.slots[i];
        if (!s.path[0]) continue;
        JsonVariantConst v = val;
        if (strcmp(s.path, path) != 0) {
            const size_t n = parentLen(s.path);
            if (!n || strlen(path) != n || strncmp(s.path, path, n)) continue;
            v = val[(const char *)(s.path + n + 1)];
        }
        float f;
        if (!asNumber(v, f)) continue;
        // Its own entry in the freshness table: the same path may feed a fixed
        // field too, and one check must not use up the other's "it moved".
        char key[12];
        snprintf(key, sizeof(key), "sk%d", i + 1);
        if (!fresh(key, src, ts, now, BusWatch::SK_SLOT_STALE_MS)) { s_stats.stale++; continue; }
        data.skVal[i] = f * CONV[s.conv < CONV_N ? s.conv : 0].mul + CONV[s.conv < CONV_N ? s.conv : 0].add;
        data.skStamp[i] = now;
        used = true;
    }
    return used;
}

// Hands the wind of this message to the pipeline, as the bus handler does.
void flushWind(uint32_t now) {
    auto cur = [&](const WindIn &w) { return BusWatch::fresh(w.at, now, WindCalc::FRESH_MS); };
    if (s_aws.isNew || s_awa.isNew) {
        if (mayWrite(data.lastWindUpdate, s_own.wind, now)) {
            const AppConfig &c = appConfig.cfg;
            WindPipeline::apparent(cur(s_aws) ? s_aws.v * (c.calAwsFactorPct / 100.f) : NAN,
                                   cur(s_awa) ? norm180(s_awa.v + c.calAwaOffsetDeg) : NAN, now);
            if (data.lastWindUpdate == now) s_own.wind = now;
        }
    }
    // References as on the bus: 4 = over water, 0 = north. The pipeline uses
    // them only while there is no apparent wind to compute from.
    if ((s_tws.isNew || s_twa.isNew || s_twd.isNew) && cur(s_tws) &&
        mayWrite(data.lastWindUpdate, s_own.wind, now)) {
        if (cur(s_twa)) WindPipeline::receivedTrue(4, s_tws.v, norm180(s_twa.v), now);
        if (cur(s_twd)) WindPipeline::receivedTrue(0, s_tws.v, norm360(s_twd.v), now);
        if (data.lastWindUpdate == now) s_own.wind = now;
    }
    s_aws.isNew = s_awa.isNew = s_tws.isNew = s_twa.isNew = s_twd.isNew = false;
}

// The subscription is for the own vessel only; this is the belt to those braces.
bool isSelf(const char *ctx) {
    if (!ctx || !s_self[0] || !strcmp(ctx, "vessels.self")) return true;
    const char *a = after(ctx, "vessels."), *b = after(s_self, "vessels.");
    return strcmp(a ? a : ctx, b ? b : s_self) == 0;
}

} // namespace

const SignalKMap::Stats &SignalKMap::stats() { return s_stats; }

void SignalKMap::connected() {
    s_helloTime = 0;
    s_helloMs   = 0;
    s_self[0]   = 0;
    s_seenCount = 0;
    s_stats.hello = false;
    s_aws = s_awa = s_tws = s_twa = s_twd = WindIn{};
}

size_t SignalKMap::subscription(char *out, size_t size) {
    size_t n = 0;
    bool full = false;
    auto add = [&](const char *path, size_t len, unsigned ms) {
        if (full) return;
        const int k = snprintf(out + n, size - n, "%s{\"path\":\"%.*s\",\"minPeriod\":%u}",
                               out[n - 1] == '[' ? "" : ",", (int)len, path, ms);
        if (k < 0 || (size_t)k >= size - n) full = true; else n += (size_t)k;
    };
    const int k = snprintf(out, size, "{\"context\":\"vessels.self\",\"subscribe\":[");
    if (k < 0 || (size_t)k >= size) return 0;
    n = (size_t)k;
    for (const Sub &s : SUBS) add(s.path, strlen(s.path), s.minMs);
    const char *dp = DEPTH_PATH[appConfig.cfg.sk.depthRef < 3 ? appConfig.cfg.sk.depthRef : 0];
    add(dp, strlen(dp), 500);
    for (const SignalKSlot &s : appConfig.cfg.sk.slots) {
        bool safe = s.path[0] != 0;             // it goes into JSON unescaped
        for (const char *q = s.path; *q; q++) if (*q == '"' || *q == '\\' || (uint8_t)*q < ' ') safe = false;
        if (!safe) continue;
        const size_t pl = parentLen(s.path);
        add(s.path, pl ? pl : strlen(s.path), 500);
    }
    if (full || size - n < 3) return 0;
    out[n++] = ']'; out[n++] = '}'; out[n] = 0;
    return n;
}

int SignalKMap::message(const char *json, size_t len, uint32_t nowMs) {
    if (!nowMs) nowMs = 1;                      // 0 means "never" in every stamp
    SK_JSON_DOC(doc);
    if (deserializeJson(doc, json, len)) return -1;

    JsonArrayConst updates = doc["updates"];
    if (updates.isNull()) {
        // The hello: {"name":..,"version":..,"self":"vessels.urn:..","timestamp":..}
        if (doc["self"].is<const char *>()) {
            strlcpy(s_self, doc["self"].as<const char *>(), sizeof(s_self));
            s_helloTime = parseIso(doc["timestamp"] | (const char *)nullptr);
            s_helloMs   = nowMs;
            s_stats.hello = true;
        }
        return 0;
    }
    if (!isSelf(doc["context"] | (const char *)nullptr)) return 0;

    int used = 0;
    auto lk = data.lock();
    // The demo owns the model while it runs.
    if (appConfig.cfg.demoMode) return 0;
    for (JsonObjectConst u : updates) {
        const int64_t ts  = parseIso(u["timestamp"] | (const char *)nullptr);
        const char   *src = u["$source"] | (const char *)nullptr;
        for (JsonObjectConst v : u["values"].as<JsonArrayConst>()) {
            const char *path = v["path"] | "";
            const bool a = apply(path, v["value"], src, ts, nowMs);
            const bool b = applySlots(path, v["value"], src, ts, nowMs);
            if (a || b) used++;
        }
    }
    flushWind(nowMs);
    s_stats.values += (uint32_t)used;
    return used;
}
