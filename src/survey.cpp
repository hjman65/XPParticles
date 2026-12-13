#include "survey.h"

#include "log.h"

#include "XPLMDataAccess.h"
#include "XPLMGraphics.h"
#include "XPLMNavigation.h"
#include "XPLMScenery.h"
#include "XPLMWeather.h"
#include "XPLMUtilities.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

const int kMaxPssListed = 60;      // paths listed
const int kMaxPssDumped = 3;       // files whose contents are copied
const int kMaxDumpLines = 400;     // lines per copied file
const uintmax_t kMaxDumpBytes = 64 * 1024;

std::string valueOf(XPLMDataRef r, XPLMDataTypeID type)
{
    char buf[256];
    if (type & xplmType_Int) {
        std::snprintf(buf, sizeof(buf), "%d", XPLMGetDatai(r));
    } else if (type & xplmType_Float) {
        std::snprintf(buf, sizeof(buf), "%g", XPLMGetDataf(r));
    } else if (type & xplmType_Double) {
        std::snprintf(buf, sizeof(buf), "%g", XPLMGetDatad(r));
    } else if (type & xplmType_FloatArray) {
        float v[8];
        const int total = XPLMGetDatavf(r, nullptr, 0, 0);
        const int n = XPLMGetDatavf(r, v, 0, 8);
        std::string s = "[";
        for (int i = 0; i < n; ++i) {
            std::snprintf(buf, sizeof(buf), "%s%g", i ? ", " : "", v[i]);
            s += buf;
        }
        if (total > n) s += ", ...";
        return s + "] (" + std::to_string(total) + " values)";
    } else if (type & xplmType_IntArray) {
        int v[8];
        const int total = XPLMGetDatavi(r, nullptr, 0, 0);
        const int n = XPLMGetDatavi(r, v, 0, 8);
        std::string s = "[";
        for (int i = 0; i < n; ++i) {
            std::snprintf(buf, sizeof(buf), "%s%d", i ? ", " : "", v[i]);
            s += buf;
        }
        if (total > n) s += ", ...";
        return s + "] (" + std::to_string(total) + " values)";
    } else {
        return "(data)";
    }
    return buf;
}

// Every registered dataref whose name contains one of the patterns.
void listDatarefs(std::ofstream& out, const char* title, const char* const* patterns, size_t numPatterns)
{
    const int count = XPLMCountDataRefs();
    out << "== " << title << " (" << count << " datarefs searched)\n";
    std::vector<XPLMDataRef> refs(static_cast<size_t>(std::max(count, 0)));
    if (count > 0) XPLMGetDataRefsByIndex(0, count, refs.data());

    std::vector<std::string> lines;
    for (XPLMDataRef r : refs) {
        if (!r) continue;
        XPLMDataRefInfo_t info = {};
        info.structSize = sizeof(info);
        XPLMGetDataRefInfo(r, &info);
        if (!info.name) continue;
        const std::string name = info.name;
        bool match = false;
        for (size_t k = 0; k < numPatterns; ++k) match = match || name.find(patterns[k]) != std::string::npos;
        if (!match) continue;
        lines.push_back(name + " = " + valueOf(r, info.type) + (info.writable ? "" : "  (read-only)"));
    }
    std::sort(lines.begin(), lines.end());
    for (const std::string& l : lines) out << l << "\n";
    if (lines.empty()) out << "(none found)\n";
    out << "\n";
}

struct PssFile {
    fs::path path;
    uintmax_t size;
};

void listParticleFiles(std::ofstream& out, const fs::path& root)
{
    std::vector<PssFile> found;
    const fs::path dirs[] = {root / "Resources", root / "Aircraft" / "Laminar Research"};
    for (const fs::path& dir : dirs) {
        std::error_code ec;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            std::string ext = it->path().extension().u8string();
            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (ext != ".pss") continue;
            found.push_back({it->path(), it->file_size(e2)});
        }
    }

    out << "== Particle system files (.pss) in Resources and Aircraft/Laminar Research: " << found.size() << "\n";
    std::sort(found.begin(), found.end(), [](const PssFile& a, const PssFile& b) { return a.path < b.path; });
    int listed = 0;
    for (const PssFile& f : found) {
        if (listed++ >= kMaxPssListed) {
            out << "... and " << (found.size() - kMaxPssListed) << " more\n";
            break;
        }
        std::error_code ec;
        out << fs::relative(f.path, root, ec).u8string() << "  (" << f.size << " bytes)\n";
    }
    out << "\n";

    // Copy a few of the smallest, so the file format can be read.
    std::vector<PssFile> bySize = found;
    std::sort(bySize.begin(), bySize.end(), [](const PssFile& a, const PssFile& b) { return a.size < b.size; });
    int dumped = 0;
    for (const PssFile& f : bySize) {
        if (dumped >= kMaxPssDumped) break;
        if (f.size == 0 || f.size > kMaxDumpBytes) continue;
        std::ifstream in(f.path, std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::error_code ec;
        out << "== Contents of " << fs::relative(f.path, root, ec).u8string() << "\n";
        if (data.find('\0') != std::string::npos) {
            out << "(binary file, not copied)\n\n";
            ++dumped;
            continue;
        }
        int lines = 0;
        size_t pos = 0;
        while (pos < data.size() && lines < kMaxDumpLines) {
            size_t nl = data.find('\n', pos);
            if (nl == std::string::npos) nl = data.size();
            std::string line = data.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            out << line << "\n";
            pos = nl + 1;
            ++lines;
        }
        if (pos < data.size()) out << "... (cut)\n";
        out << "\n";
        ++dumped;
    }
}

} // namespace

bool runSurvey(const std::string& reportPath)
{
    std::ofstream out(fs::u8path(reportPath), std::ios::trunc);
    if (!out) {
        xppLog("Survey: could not write %s", reportPath.c_str());
        return false;
    }
    char sys[2048] = {0};
    XPLMGetSystemPath(sys);
    int xpVersion = 0, sdkVersion = 0;
    XPLMHostApplicationID app;
    XPLMGetVersions(&xpVersion, &sdkVersion, &app);
    out << "XPParticles survey. X-Plane version " << xpVersion << ", SDK " << sdkVersion << "\n\n";

    // Rain, particles, snow on the ground and runways (wxr/twxr: xa-snow wrote
    // snow_now, ice_now and twxr/snow_area_width), runway conditions, spray.
    const char* patterns[] = {"sim/private/controls/rain/", "sim/private/controls/particle",
                              "sim/private/controls/wxr/", "sim/private/controls/twxr/", "runway_friction",
                              "snow", "spray", "splash", "puddle",
                              "sim/private/controls/precip", "sim/private/controls/snow"};
    listDatarefs(out, "X-Plane rain, particle, snow and runway settings", patterns, sizeof(patterns) / sizeof(patterns[0]));
    listParticleFiles(out, fs::u8path(sys));
    out.close();
    xppLog("Survey written to %s", reportPath.c_str());
    return static_cast<bool>(out);
}

// ------------------------------------------------------------- snow report

namespace {

// XPLMWeatherInfo_t as X-Plane 12.4.4 (SDK 4.4) has it: the plugin builds
// with SDK 4.2, whose headers stop before temp_layers unless XPLM420 is
// defined, and lack snow_coverage_pct.
struct WeatherInfo44 {
    int structSize;
    float temperature_alt, dewpoint_alt, pressure_alt, precip_rate_alt, wind_dir_alt, wind_spd_alt, turbulence_alt,
        wave_height, wave_length;
    int wave_dir;
    float wave_speed, visibility, precip_rate, thermal_climb, pressure_sl;
    XPLMWeatherInfoWinds_t wind_layers[13];
    XPLMWeatherInfoClouds_t cloud_layers[3];
    float temp_layers[13], dewp_layers[13];
    float troposphere_alt, troposphere_temp, age, radius_nm, max_altitude_msl_ft;
    float snow_coverage_pct; // 0..1
};

double getD(const char* name, double fallback = -9999)
{
    XPLMDataRef r = XPLMFindDataRef(name);
    if (!r) return fallback;
    const XPLMDataTypeID t = XPLMGetDataRefTypes(r);
    if (t & xplmType_Double) return XPLMGetDatad(r);
    if (t & xplmType_Float) return XPLMGetDataf(r);
    if (t & xplmType_Int) return XPLMGetDatai(r);
    return fallback;
}

} // namespace

bool writeSnowReport(const std::string& reportPath)
{
    std::ofstream out(fs::u8path(reportPath), std::ios::trunc);
    if (!out) {
        xppLog("Snow report: could not write %s", reportPath.c_str());
        return false;
    }
    int xpVersion = 0, sdkVersion = 0;
    XPLMHostApplicationID app;
    XPLMGetVersions(&xpVersion, &sdkVersion, &app);
    const double lat = getD("sim/flightmodel/position/latitude"), lon = getD("sim/flightmodel/position/longitude");
    const double elev = getD("sim/flightmodel/position/elevation");
    const double agl = getD("sim/flightmodel/position/y_agl");
    const double ground = elev - agl;
    char buf[512];
    out << "XPParticles snow report. X-Plane version " << xpVersion << ", SDK " << sdkVersion << "\n";
    std::snprintf(buf, sizeof(buf),
                  "Aircraft at %.4f, %.4f; ground %.0f m above sea level. Sim date: day %.0f of the year, local time "
                  "%.2f h, zulu %.2f h; uses the computer's date and time: %.0f\n\n",
                  lat, lon, ground, getD("sim/time/local_date_days"), getD("sim/time/local_time_sec") / 3600,
                  getD("sim/time/zulu_time_sec") / 3600, getD("sim/time/use_system_time"));
    out << buf;

    // The nearest airport's last downloaded METAR (US ones report snow depth as "4/xxx" inches).
    {
        float flat = static_cast<float>(lat), flon = static_cast<float>(lon);
        XPLMNavRef apt = XPLMFindNavAid(nullptr, nullptr, &flat, &flon, nullptr, xplm_Nav_Airport);
        char id[32] = {0};
        if (apt != XPLM_NAV_NOT_FOUND) XPLMGetNavAidInfo(apt, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, id, nullptr, nullptr);
        XPLMFixedString150_t metar;
        std::memset(&metar, 0, sizeof(metar));
        if (id[0]) XPLMGetMETARForAirport(id, &metar);
        metar.buffer[sizeof(metar.buffer) - 1] = 0;
        out << "Nearest airport " << (id[0] ? id : "(none)") << ", METAR X-Plane downloaded: "
            << (metar.buffer[0] ? metar.buffer : "(none: X-Plane isn't on real weather, or has none for it)") << "\n\n";
    }

    // X-Plane's snow cover, on a grid around the aircraft (north at the top).
    const int n = 11;               // points per side
    const double stepKm = 8;        // apart
    const double dLat = stepKm / 111.2, dLon = stepKm / (111.2 * std::max(0.1, std::cos(lat * 3.14159265358979 / 180)));
    std::vector<float> cover(static_cast<size_t>(n * n), -1), height(static_cast<size_t>(n * n), -9999);
    int answered = 0, detailed = 0;
    double maxCover = 0, sum = 0;
    XPLMProbeRef probe = XPLMCreateProbe(xplm_ProbeY);
    for (int r = 0; r < n; ++r)
        for (int c = 0; c < n; ++c) {
            const double plat = lat + (n / 2 - r) * dLat, plon = lon + (c - n / 2) * dLon;
            WeatherInfo44 w;
            std::memset(&w, 0, sizeof(w));
            w.structSize = sizeof(w);
            w.snow_coverage_pct = -1;
            detailed += XPLMGetWeatherAtLocation(plat, plon, ground,
                                                 reinterpret_cast<XPLMWeatherInfo_t*>(&w)) ? 1 : 0;
            const size_t i = static_cast<size_t>(r * n + c);
            cover[i] = w.snow_coverage_pct;
            if (w.snow_coverage_pct >= 0) {
                ++answered;
                maxCover = std::max(maxCover, static_cast<double>(w.snow_coverage_pct));
                sum += w.snow_coverage_pct;
            }
            // The terrain's height there, if X-Plane has that scenery loaded.
            double x, y, z;
            XPLMWorldToLocal(plat, plon, 0, &x, &y, &z);
            XPLMProbeInfo_t pi;
            pi.structSize = sizeof(pi);
            if (XPLMProbeTerrainXYZ(probe, static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), &pi) ==
                xplm_ProbeHitTerrain) {
                double la, lo, al;
                XPLMLocalToWorld(pi.locationX, pi.locationY, pi.locationZ, &la, &lo, &al);
                height[i] = static_cast<float>(al);
            }
        }
    XPLMDestroyProbe(probe);

    out << "== Snow cover in X-Plane's weather (percent; 'x' = not reported), " << n << " x " << n << " points "
        << stepKm << " km apart, the aircraft in the middle, north at the top\n";
    for (int r = 0; r < n; ++r) {
        for (int c = 0; c < n; ++c) {
            const float v = cover[static_cast<size_t>(r * n + c)];
            if (v < 0) std::snprintf(buf, sizeof(buf), "    x");
            else std::snprintf(buf, sizeof(buf), " %4.0f", v * 100);
            out << buf;
        }
        out << "\n";
    }
    out << "\n== Terrain height at the same points (m; '-' = scenery not loaded there)\n";
    for (int r = 0; r < n; ++r) {
        for (int c = 0; c < n; ++c) {
            const float h = height[static_cast<size_t>(r * n + c)];
            if (h < -9000) std::snprintf(buf, sizeof(buf), "     -");
            else std::snprintf(buf, sizeof(buf), " %5.0f", h);
            out << buf;
        }
        out << "\n";
    }

    out << "\n== Summary\n";
    const double source = getD("sim/weather/region/weather_source");
    std::snprintf(buf, sizeof(buf), "Weather source: %.0f (as far as known: 0 = preset, 1 = real weather, 2 = "
                  "controlpad, 3 = plugin)\n", source);
    out << buf;
    if (answered == 0)
        out << "X-Plane gave no snow cover: this X-Plane doesn't report it to plugins (needs 12.4.4 or later).\n";
    else {
        std::snprintf(buf, sizeof(buf), "Snow cover reported at %d of %d points: up to %.0f%%, %.0f%% on average.\n",
                      answered, n * n, maxCover * 100, sum / answered * 100);
        out << buf;
    }
    std::snprintf(buf, sizeof(buf), "Points with an airport report (METAR) close by: %d of %d.\n", detailed, n * n);
    out << buf;
    std::snprintf(buf, sizeof(buf), "Snow X-Plane draws here now (wxr/snow_now): %g; runway condition "
                  "(runway_friction): %g\n\n", getD("sim/private/controls/wxr/snow_now"),
                  getD("sim/weather/region/runway_friction"));
    out << buf;

    const char* patterns[] = {"snow", "sim/private/controls/wxr/", "sim/private/controls/twxr/", "runway_friction",
                              "sim/weather/region/weather_source", "sim/weather/region/change_mode",
                              "sim/weather/region/update_immediately", "sim/time/use_system_time",
                              "sim/time/local_date_days"};
    listDatarefs(out, "X-Plane's snow, weather source and date settings", patterns,
                 sizeof(patterns) / sizeof(patterns[0]));
    out.close();
    xppLog("Snow report written to %s (snow cover reported at %d of %d points, up to %.0f%%)", reportPath.c_str(),
           answered, n * n, maxCover * 100);
    return static_cast<bool>(out);
}
