#include "weather_test.h"

#include "log.h"

#include "XPLMDataAccess.h"
#include "XPLMProcessing.h"
#include "XPLMUtilities.h"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace weather_test {
namespace {

const char* const kPrefix = "sim/weather/region/";

// One of X-Plane's weather values (a number or an array) and what it was.
struct Value {
    const char* name;
    XPLMDataRef ref = nullptr;
    int size = 0; // 0 = a single number
    bool isInt = false;
    std::vector<float> saved = {};
};

enum {
    kImmediate, kMode, kRain, kSeaTemp, kVariability, kTemps, kCloudType, kCloudCover, kCloudBase, kCloudTops, kVisibility, kCount
};
Value gValues[kCount] = {{"update_immediately"}, {"change_mode"}, {"rain_percent"}, {"sealevel_temperature_c"},
                         {"variability_pct"}, {"temperatures_aloft_deg_c"}, {"cloud_type"},
                         {"cloud_coverage_percent"}, {"cloud_base_msl_m"}, {"cloud_tops_msl_m"}, {"visibility_reported_sm"}};
bool gFound = false, gActive = false;
double gSetAt = 0;
double gRegenAt = -1; // when to have X-Plane rebuild its weather; -1 = not wanted
int gReports = 0;

// After a test ends: whether X-Plane's weather settles or keeps jumping.
struct Watched {
    const char* name;
    double first = 0, last = 0, lo = 0, hi = 0;
    int turns = 0, dir = 0; // how often it went the other way
};
Watched gWatched[] = {{"sim/weather/region/visibility_reported_sm"}, {"sim/weather/region/rain_percent"},
                      {"sim/weather/view/rain_ratio"}, {"sim/weather/view/snow_ratio"},
                      {"sim/weather/region/weather_source"}, {"sim/weather/region/change_mode"}};
double gWatchUntil = -1; // -1 = not watching

std::vector<float> read(const Value& v)
{
    if (!v.ref) return {};
    if (v.size > 0) {
        std::vector<float> a(static_cast<size_t>(v.size), 0.0f);
        XPLMGetDatavf(v.ref, a.data(), 0, v.size);
        return a;
    }
    return {v.isInt ? static_cast<float>(XPLMGetDatai(v.ref)) : XPLMGetDataf(v.ref)};
}

void write(const Value& v, std::vector<float> a)
{
    if (!v.ref || a.empty() || !XPLMCanWriteDataRef(v.ref)) return;
    if (v.size > 0) XPLMSetDatavf(v.ref, a.data(), 0, std::min(v.size, static_cast<int>(a.size())));
    else if (v.isInt) XPLMSetDatai(v.ref, static_cast<int>(a[0]));
    else XPLMSetDataf(v.ref, a[0]);
}

void find()
{
    if (gFound) return;
    gFound = true;
    for (Value& v : gValues) {
        char name[128];
        std::snprintf(name, sizeof(name), "%s%s", kPrefix, v.name);
        v.ref = XPLMFindDataRef(name);
        if (!v.ref || !XPLMCanWriteDataRef(v.ref)) {
            xppLog("Weather test: X-Plane doesn't let plugins set %s", name);
            continue;
        }
        const XPLMDataTypeID t = XPLMGetDataRefTypes(v.ref);
        if (t & xplmType_FloatArray) v.size = std::max(0, XPLMGetDatavf(v.ref, nullptr, 0, 0));
        else v.isInt = !(t & xplmType_Float) && (t & xplmType_Int);
    }
}

double number(const char* name)
{
    const XPLMDataRef r = XPLMFindDataRef(name);
    if (!r) return -1;
    const XPLMDataTypeID t = XPLMGetDataRefTypes(r);
    return t & xplmType_Double ? XPLMGetDatad(r) : t & xplmType_Float ? XPLMGetDataf(r) : XPLMGetDatai(r);
}

void watch()
{
    const bool start = gWatchUntil < 0;
    if (start) gWatchUntil = XPLMGetElapsedTime() + 30;
    for (Watched& w : gWatched) {
        const double v = number(w.name);
        if (start) {
            w.first = w.last = w.lo = w.hi = v;
            w.turns = w.dir = 0;
            continue;
        }
        const int dir = v > w.last + 0.01 ? 1 : v < w.last - 0.01 ? -1 : 0;
        if (dir != 0 && w.dir != 0 && dir != w.dir) ++w.turns;
        if (dir != 0) w.dir = dir;
        w.last = v;
        w.lo = std::min(w.lo, v);
        w.hi = std::max(w.hi, v);
    }
    if (start || XPLMGetElapsedTime() < gWatchUntil) return;
    gWatchUntil = -1;
    for (const Watched& w : gWatched)
        xppLog("30 s after the weather test: %s %.2f -> %.2f (between %.2f and %.2f)%s", w.name, w.first, w.last, w.lo, w.hi,
               w.turns >= 3 ? ", KEEPS JUMPING" : "");
}

} // namespace

void set(bool snow, float amount, float visibility)
{
    find();
    if (!gActive)
        for (Value& v : gValues) v.saved = read(v);
    gActive = true;
    gWatchUntil = -1;

    const double ground = std::max(0.0, number("sim/flightmodel/position/elevation") -
                                            std::max(0.0, number("sim/flightmodel/position/y_agl")));
    const double field = snow ? -8 : 12; // C on the ground here
    auto at = [&](double m) { return static_cast<float>(std::max(field - 0.0065 * (m - ground), -56.5)); };

    write(gValues[kImmediate], {1});
    write(gValues[kMode], {3}); // static: X-Plane's real weather lets go
    write(gValues[kVariability], {0}); // the same everywhere
    write(gValues[kSeaTemp], {at(0)});
    if (const XPLMDataRef alts = XPLMFindDataRef("sim/weather/region/temperature_altitude_msl_m")) {
        std::vector<float> m(static_cast<size_t>(gValues[kTemps].size), 0.0f);
        if (!m.empty() && XPLMGetDatavf(alts, m.data(), 0, static_cast<int>(m.size())) == static_cast<int>(m.size()) &&
            m.back() > 1000) {
            for (float& a : m) a = at(a);
            write(gValues[kTemps], m);
        }
    }
    // One overcast layer, thick enough to rain from; the other two empty.
    const float base = static_cast<float>(ground + 900), tops = static_cast<float>(ground + 5500);
    write(gValues[kCloudType], {3, 0, 0}); // cumulonimbus
    write(gValues[kCloudCover], {1, 0, 0});
    write(gValues[kCloudBase], {base, tops + 1000, tops + 3000});
    write(gValues[kCloudTops], {tops, tops + 1500, tops + 3500});
    write(gValues[kRain], {amount});
    write(gValues[kVisibility], {visibility});
    xppLog("Weather test: asked X-Plane for %s, rain_percent %.2f, %.0f C on the ground, visibility %.2f miles",
           snow ? "snow" : "rain", amount, field, visibility);
    gSetAt = XPLMGetElapsedTime();
    gRegenAt = gSetAt + 0.5;
    gReports = 0;
}

void restore()
{
    if (!gActive) return;
    gActive = false;
    // The mode last: it may hand the weather back to X-Plane's real weather.
    for (int i = kRain; i < kCount; ++i) write(gValues[i], gValues[i].saved);
    write(gValues[kMode], gValues[kMode].saved);
    write(gValues[kImmediate], gValues[kImmediate].saved);
    gRegenAt = XPLMGetElapsedTime() + 0.5;
    xppLog("Weather test: off, the weather from before is back");
    gWatchUntil = -1;
    watch();
}

bool active() { return gActive; }

void leave()
{
    if (gActive)
        xppLog("Weather test: the plugin is stopping; the test weather stays (change it in X-Plane's weather settings)");
    gActive = false;
    gRegenAt = -1;
    gWatchUntil = -1;
}

void poll()
{
    // X-Plane eases from one weather to the next, which takes minutes from
    // heavy to light rain: have it start over with the new weather instead,
    // a moment after the values are set.
    if (gRegenAt >= 0 && XPLMGetElapsedTime() >= gRegenAt) {
        gRegenAt = -1;
        const XPLMCommandRef c = XPLMFindCommand("sim/operation/regen_weather");
        if (c) XPLMCommandOnce(c);
        xppLog("Weather test: %s", c ? "X-Plane rebuilds its weather now (regen_weather)"
                                     : "this X-Plane has no regen_weather command; the weather changes slowly");
    }
    if (gWatchUntil >= 0) watch();
    static const double when[] = {3, 15, 75}; // s; clouds may take X-Plane a minute
    if (!gActive || gReports >= 3 || XPLMGetElapsedTime() - gSetAt < when[gReports]) return;
    xppLog("Weather test after %.0f s: rain_percent %.2f, rain on the aircraft %.2f, at the camera rain %.2f snow %.2f, "
           "outside %.1f C, weather source %.0f, change mode %.0f",
           when[gReports], number("sim/weather/region/rain_percent"),
           number("sim/weather/aircraft/precipitation_on_aircraft_ratio"), number("sim/weather/view/rain_ratio"),
           number("sim/weather/view/snow_ratio"), number("sim/weather/aircraft/temperature_ambient_deg_c"),
           number("sim/weather/region/weather_source"), number("sim/weather/region/change_mode"));
    ++gReports;
}

} // namespace weather_test
