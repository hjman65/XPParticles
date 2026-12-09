#include "aircraft_lights.h"

#include "log.h"

#include "XPLMPlanes.h"
#include "XPLMUtilities.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;

namespace {

const double kPi = 3.14159265358979323846;
const double kMaxAimDeg = 50; // landing, taxi and turnoff lights aim at most this far off the nose

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

double dotv(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double lenv(const Vec3& a) { return std::sqrt(dotv(a, a)); }
Vec3 subv(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }

// Parameter names of X-Plane's named lights (LIGHT_PARAM_DEF <name> <n> <names...>),
// from its light definition files. Read once.
const std::map<std::string, std::vector<std::string>>& lightDefs()
{
    static std::map<std::string, std::vector<std::string>> defs;
    static bool read = false;
    if (read) return defs;
    read = true;
    xppLog("Looking for X-Plane's light definitions");
    char sys[2048] = {0};
    XPLMGetSystemPath(sys);
    std::error_code ec;
    int files = 0;
    fs::recursive_directory_iterator it(fs::u8path(sys) / "Resources", fs::directory_options::skip_permission_denied,
                                        ec),
        end;
    for (; !ec && it != end; it.increment(ec)) {
        const std::string name = lower(it->path().filename().u8string());
        if (name.find("light") == std::string::npos || it->path().extension() != ".txt") continue;
        std::ifstream in(it->path());
        std::string line;
        bool any = false;
        while (std::getline(in, line)) {
            std::istringstream ls(line);
            std::string key, light;
            int n = 0;
            if (!(ls >> key) || key != "LIGHT_PARAM_DEF" || !(ls >> light >> n)) continue;
            std::vector<std::string> params;
            std::string p;
            while (static_cast<int>(params.size()) < n && ls >> p) params.push_back(p);
            defs[light] = params;
            any = true;
        }
        files += any;
    }
    xppLog("Light definitions found: %d named lights with parameters, from %d file(s)", static_cast<int>(defs.size()),
           files);
    return defs;
}

int indexOf(const std::vector<std::string>& v, const char* name)
{
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i] == name) return static_cast<int>(i);
    return -1;
}

bool isBeamName(const std::string& n, bool& taxi)
{
    const std::string l = lower(n);
    taxi = l.find("taxi") != std::string::npos || l.find("turnoff") != std::string::npos ||
           l.find("runway") != std::string::npos;
    return taxi || l.find("landing") != std::string::npos;
}

// Cone half-angle from a light's width parameter: X-Plane gives spill cones
// as a cosine. Values that don't look like one fall back to typical beams.
double halfAngle(double w, bool taxi)
{
    double deg;
    if (w >= 0.5 && w < 1.0) deg = std::acos(w) * 180.0 / kPi;
    else if (w > 0.0 && w < 0.5) deg = std::acos(1.0 - w) * 180.0 / kPi;
    else deg = taxi ? 25 : 12;
    return std::min(std::max(deg, 3.0), 40.0);
}

struct Found {
    Vec3 pos, dir;
    double half;
    bool taxi;
    AcfBeam::Ratio ratio;
    double rawWidth;
    std::string name;  // light name, or LIGHT_SPILL_CUSTOM's dataref
    std::string raw;   // the OBJ line's parameters, for the log
    bool spill = false; // lights the scene (not only a glow seen from outside)
    std::vector<AcfBeam::Cond> conds;
    std::string condText;
    double cd = 0;
};

// An OBJ animation transform: p' = R p + t.
struct Xf {
    double r[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    Vec3 t;
    Vec3 point(const Vec3& p) const { return add3(dir(p), t); }
    Vec3 dir(const Vec3& p) const
    {
        return {r[0][0] * p.x + r[0][1] * p.y + r[0][2] * p.z, r[1][0] * p.x + r[1][1] * p.y + r[1][2] * p.z,
                r[2][0] * p.x + r[2][1] * p.y + r[2][2] * p.z};
    }
    static Vec3 add3(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    // this * b: b applies first, as nested OBJ animations do.
    Xf then(const Xf& b) const
    {
        Xf o;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) o.r[i][j] = r[i][0] * b.r[0][j] + r[i][1] * b.r[1][j] + r[i][2] * b.r[2][j];
        o.t = point(b.t);
        return o;
    }
    static Xf translate(const Vec3& v)
    {
        Xf o;
        o.t = v;
        return o;
    }
    static Xf rotate(Vec3 a, double deg)
    {
        Xf o;
        const double n = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
        if (n < 1e-9) return o;
        a = {a.x / n, a.y / n, a.z / n};
        const double c = std::cos(deg * kPi / 180), s = std::sin(deg * kPi / 180), k = 1 - c;
        o.r[0][0] = c + a.x * a.x * k;
        o.r[0][1] = a.x * a.y * k - a.z * s;
        o.r[0][2] = a.x * a.z * k + a.y * s;
        o.r[1][0] = a.y * a.x * k + a.z * s;
        o.r[1][1] = c + a.y * a.y * k;
        o.r[1][2] = a.y * a.z * k - a.x * s;
        o.r[2][0] = a.z * a.x * k - a.y * s;
        o.r[2][1] = a.z * a.y * k + a.x * s;
        o.r[2][2] = c + a.z * a.z * k;
        return o;
    }
};

double readRef(XPLMDataRef ref, int index)
{
    if (!ref) return 0;
    const XPLMDataTypeID t = XPLMGetDataRefTypes(ref);
    if (index >= 0 && (t & xplmType_FloatArray)) {
        float v = 0;
        XPLMGetDatavf(ref, &v, index, 1);
        return v;
    }
    if (index >= 0 && (t & xplmType_IntArray)) {
        int v = 0;
        XPLMGetDatavi(ref, &v, index, 1);
        return v;
    }
    if (t & xplmType_Double) return XPLMGetDatad(ref);
    if (t & xplmType_Float) return XPLMGetDataf(ref);
    if (t & xplmType_Int) return XPLMGetDatai(ref);
    if (t & xplmType_FloatArray) {
        float v = 0;
        XPLMGetDatavf(ref, &v, 0, 1);
        return v;
    }
    if (t & xplmType_IntArray) {
        int v = 0;
        XPLMGetDatavi(ref, &v, 0, 1);
        return v;
    }
    return 0;
}

AcfBeam::Ratio ratioRef(const std::string& spec, bool taxi, int index)
{
    AcfBeam::Ratio r;
    std::string name = spec;
    const size_t br = spec.find('[');
    if (br != std::string::npos) {
        name = spec.substr(0, br);
        index = std::atoi(spec.c_str() + br + 1);
    }
    if (!name.empty()) r.ref = XPLMFindDataRef(name.c_str());
    if (!r.ref) {
        r.ref = XPLMFindDataRef(taxi ? "sim/flightmodel2/lights/taxi_lights_brightness_ratio"
                                     : "sim/flightmodel2/lights/landing_lights_brightness_ratio");
    }
    const bool own = r.ref && !name.empty() && XPLMFindDataRef(name.c_str()) == r.ref;
    r.name = own ? name
                 : std::string(taxi ? "sim/flightmodel2/lights/taxi_lights_brightness_ratio"
                                    : "sim/flightmodel2/lights/landing_lights_brightness_ratio");
    if (r.ref && (XPLMGetDataRefTypes(r.ref) & (xplmType_FloatArray | xplmType_IntArray))) {
        r.index = std::max(index, 0);
        r.name += "[" + std::to_string(r.index) + "]";
    }
    return r;
}

// A dataref's current value from an OBJ's "name" or "name[i]" (0 if unknown).
double objRef(const std::string& spec)
{
    std::string name = spec;
    int index = -1;
    const size_t br = spec.find('[');
    if (br != std::string::npos) {
        name = spec.substr(0, br);
        index = std::atoi(spec.c_str() + br + 1);
    }
    if (name == "none" || name.empty()) return 0;
    return readRef(XPLMFindDataRef(name.c_str()), index);
}

// Piecewise-linear value at v from (key, value) pairs, held at the ends.
template <class T> T keyed(const std::vector<std::pair<double, T>>& k, double v, T (*lerp)(const T&, const T&, double))
{
    if (k.empty()) return T{};
    if (v <= k.front().first) return k.front().second;
    for (size_t i = 1; i < k.size(); ++i)
        if (v <= k[i].first) {
            const double span = k[i].first - k[i - 1].first;
            return lerp(k[i - 1].second, k[i].second, span > 0 ? (v - k[i - 1].first) / span : 0);
        }
    return k.back().second;
}
double lerpD(const double& a, const double& b, double f) { return a + (b - a) * f; }
Vec3 lerpV(const Vec3& a, const Vec3& b, double f) { return {a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f, a.z + (b.z - a.z) * f}; }

void readObj(const fs::path& file, const Vec3& offset, const Vec3& cg, std::vector<Found>& out,
             std::vector<Found>& generic, int& lines)
{
    std::ifstream in(file);
    if (!in) return;
    const auto& defs = lightDefs();
    std::string line;
    // The OBJ's animations (at the datarefs' current values), so each lamp
    // sits and aims where the model puts it: add-ons place lamps with
    // ANIM_trans / ANIM_rotate around them.
    std::vector<Xf> xf(1);
    std::vector<std::pair<double, Vec3>> transKeys;
    std::vector<std::pair<double, double>> rotKeys;
    std::string keyRef;
    Vec3 rotAxis;
    auto place = [&](Found& f, double x, double y, double z) {
        const Vec3 p = xf.back().point({x, y, z});
        f.pos = {p.x + offset.x - cg.x, p.y + offset.y - cg.y, p.z + offset.z - cg.z};
        f.dir = xf.back().dir(f.dir);
    };
    // ANIM_show / ANIM_hide in the open ANIM_begin blocks.
    std::vector<std::vector<std::pair<AcfBeam::Cond, std::string>>> anims;
    auto conditions = [&](Found& f) {
        for (const auto& level : anims)
            for (const auto& c : level) {
                f.conds.push_back(c.first);
                f.condText += (f.condText.empty() ? "" : "; ") + c.second;
            }
    };
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::string key;
        if (!(ls >> key)) continue;
        if (key == "ANIM_begin") {
            anims.emplace_back();
            xf.push_back(xf.back());
            continue;
        }
        if (key == "ANIM_end") {
            if (!anims.empty()) anims.pop_back();
            if (xf.size() > 1) xf.pop_back();
            continue;
        }
        if (key == "ANIM_trans") {
            double x1, y1, z1, x2, y2, z2, v1 = 0, v2 = 0;
            std::string ref;
            if (!(ls >> x1 >> y1 >> z1 >> x2 >> y2 >> z2)) continue;
            ls >> v1 >> v2 >> ref;
            double f = 0;
            if (v2 != v1 && !ref.empty()) f = std::min(std::max((objRef(ref) - v1) / (v2 - v1), 0.0), 1.0);
            xf.back() = xf.back().then(Xf::translate(lerpV({x1, y1, z1}, {x2, y2, z2}, f)));
            continue;
        }
        if (key == "ANIM_rotate") {
            double ax, ay, az, r1, r2, v1 = 0, v2 = 0;
            std::string ref;
            if (!(ls >> ax >> ay >> az >> r1 >> r2)) continue;
            ls >> v1 >> v2 >> ref;
            double f = 0;
            if (v2 != v1 && !ref.empty()) f = std::min(std::max((objRef(ref) - v1) / (v2 - v1), 0.0), 1.0);
            xf.back() = xf.back().then(Xf::rotate({ax, ay, az}, lerpD(r1, r2, f)));
            continue;
        }
        if (key == "ANIM_trans_begin") {
            transKeys.clear();
            ls >> keyRef;
            continue;
        }
        if (key == "ANIM_trans_key") {
            double v, x, y, z;
            if (ls >> v >> x >> y >> z) transKeys.push_back({v, {x, y, z}});
            continue;
        }
        if (key == "ANIM_trans_end") {
            xf.back() = xf.back().then(Xf::translate(keyed(transKeys, objRef(keyRef), lerpV)));
            continue;
        }
        if (key == "ANIM_rotate_begin") {
            rotKeys.clear();
            ls >> rotAxis.x >> rotAxis.y >> rotAxis.z >> keyRef;
            continue;
        }
        if (key == "ANIM_rotate_key") {
            double v, a;
            if (ls >> v >> a) rotKeys.push_back({v, a});
            continue;
        }
        if (key == "ANIM_rotate_end") {
            xf.back() = xf.back().then(Xf::rotate(rotAxis, keyed(rotKeys, objRef(keyRef), lerpD)));
            continue;
        }
        if (key == "ANIM_show" || key == "ANIM_hide") {
            double v1, v2;
            std::string ref;
            if (!(ls >> v1 >> v2 >> ref) || anims.empty()) continue;
            AcfBeam::Cond c;
            c.lo = std::min(v1, v2);
            c.hi = std::max(v1, v2);
            c.show = key == "ANIM_show";
            c.name = ref;
            std::string name = ref;
            const size_t br = ref.find('[');
            if (br != std::string::npos) {
                name = ref.substr(0, br);
                c.index = std::atoi(ref.c_str() + br + 1);
            }
            c.ref = XPLMFindDataRef(name.c_str());
            std::ostringstream t;
            t << (c.show ? "show" : "hide") << " if " << ref << " in " << c.lo << ".." << c.hi
              << (c.ref ? "" : " (dataref not found: ignored)");
            if (c.ref) anims.back().push_back({c, t.str()});
            else anims.back().push_back({AcfBeam::Cond{}, t.str()});
            continue;
        }
        if (key == "LIGHT_PARAM") {
            std::string name;
            double x, y, z;
            if (!(ls >> name >> x >> y >> z)) continue;
            bool taxi;
            // Generic lights: only logged (add-ons often drive their landing
            // lights with them), not used yet.
            const bool isGeneric = lower(name).find("generic") != std::string::npos;
            if (!isGeneric && !isBeamName(name, taxi)) continue;
            if (isGeneric) taxi = false;
            else ++lines;
            auto d = defs.find(name);
            if (d == defs.end()) continue;
            std::vector<std::string> vals;
            std::string v;
            while (ls >> v) vals.push_back(v);
            const auto& pn = d->second;
            const int dx = indexOf(pn, "DX"), dy = indexOf(pn, "DY"), dz = indexOf(pn, "DZ");
            if (dx < 0 || dy < 0 || dz < 0 || std::max({dx, dy, dz}) >= static_cast<int>(vals.size())) continue;
            int wi = indexOf(pn, "WIDTH");
            if (wi < 0) wi = indexOf(pn, "SEMI");
            const int ii = indexOf(pn, "INDEX");
            Found f;
            f.dir = {std::atof(vals[dx].c_str()), std::atof(vals[dy].c_str()), std::atof(vals[dz].c_str())};
            f.rawWidth = (wi >= 0 && wi < static_cast<int>(vals.size())) ? std::atof(vals[wi].c_str()) : -1;
            const int index = (ii >= 0 && ii < static_cast<int>(vals.size())) ? std::atoi(vals[ii].c_str()) : 0;
            place(f, x, y, z);
            f.taxi = taxi;
            f.name = name;
            for (const std::string& x : vals) {
                f.raw += x + " ";
                if (x.size() > 2 && x.compare(x.size() - 2, 2, "cd") == 0) f.cd = std::atof(x.c_str());
            }
            if (ii < 0) f.raw += "(no INDEX parameter: uses light 0)";
            f.spill = lower(name).find("_sp") != std::string::npos;
            f.half = halfAngle(f.rawWidth, taxi);
            f.ratio = ratioRef("", taxi, index);
            conditions(f);
            if (isGeneric) {
                f.ratio.name = "generic_lights_brightness_ratio[" + std::to_string(index) + "]";
                if (lenv(f.dir) > 1e-6) generic.push_back(f);
                continue;
            }
            if (lenv(f.dir) > 1e-6) out.push_back(f);
        } else if (key == "LIGHT_SPILL_CUSTOM") {
            // x y z r g b a size dx dy dz semi dataref
            double x, y, z, r, g, b, a, size, dx, dy, dz, semi;
            std::string ref;
            if (!(ls >> x >> y >> z >> r >> g >> b >> a >> size >> dx >> dy >> dz >> semi)) continue;
            ls >> ref;
            bool taxi;
            if (!isBeamName(ref, taxi)) continue;
            ++lines;
            Found f;
            f.dir = {dx, dy, dz};
            place(f, x, y, z);
            f.rawWidth = semi;
            f.taxi = taxi;
            f.name = "LIGHT_SPILL_CUSTOM " + ref;
            f.raw = ref;
            f.spill = true;
            f.half = halfAngle(semi, taxi);
            f.ratio = ratioRef(ref, taxi, 0);
            conditions(f);
            if (lenv(f.dir) > 1e-6) out.push_back(f);
        }
    }
}

} // namespace

// Logs X-Plane's light switches and brightnesses going on (above 0.5) or
// off, so the user can flip each switch and see which one moves. Lights
// that keep blinking (beacons, strobes) are muted after a few changes.
void AircraftLights::watch()
{
    struct Watched {
        const char* name;
        XPLMDataRef ref;
        std::vector<signed char> on;
        std::vector<int> changes;
    };
    static const char* names[] = {"sim/flightmodel2/lights/landing_lights_brightness_ratio",
                                  "sim/cockpit2/switches/landing_lights_switch",
                                  "sim/flightmodel2/lights/taxi_lights_brightness_ratio",
                                  "sim/cockpit2/switches/taxi_light_on",
                                  "sim/flightmodel2/lights/generic_lights_brightness_ratio",
                                  "sim/cockpit2/switches/generic_lights_switch"};
    static std::vector<Watched> w;
    if (w.empty())
        for (const char* n : names) w.push_back({n, XPLMFindDataRef(n), {}, {}});
    for (Watched& d : w) {
        if (!d.ref) continue;
        const XPLMDataTypeID t = XPLMGetDataRefTypes(d.ref);
        float v[128] = {0};
        int n = 0;
        if (t & xplmType_FloatArray) n = XPLMGetDatavf(d.ref, v, 0, 128);
        else if (t & xplmType_IntArray) {
            int iv[128] = {0};
            n = XPLMGetDatavi(d.ref, iv, 0, 128);
            for (int i = 0; i < n; ++i) v[i] = static_cast<float>(iv[i]);
        } else if (t & xplmType_Float) {
            v[0] = XPLMGetDataf(d.ref);
            n = 1;
        } else if (t & xplmType_Int) {
            v[0] = static_cast<float>(XPLMGetDatai(d.ref));
            n = 1;
        }
        n = std::min(std::max(n, 0), 128);
        if (static_cast<int>(d.on.size()) != n) {
            d.on.assign(n, -1);
            d.changes.assign(n, 0);
        }
        for (int i = 0; i < n; ++i) {
            const signed char on = v[i] > 0.5f;
            if (d.on[i] == on) continue;
            const bool first = d.on[i] < 0;
            d.on[i] = on;
            if (first || d.changes[i] > 8) continue;
            if (++d.changes[i] > 8) {
                xppLog("Light watch: %s[%d] keeps blinking; no longer logged", d.name, i);
                continue;
            }
            xppLog("Light watch: %s[%d] %s", d.name, i, on ? "ON" : "off");
        }
    }
}

std::string AcfBeam::sources() const
{
    std::string s;
    for (const Ratio& r : ratios) s += (s.empty() ? "" : ", ") + r.name;
    if (s.empty()) s = "?";
    if (!condText.empty()) s += "; " + condText;
    return s;
}

std::string AircraftLights::state(const AcfBeam& b)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(1);
    bool shown = true;
    for (const AcfBeam::Cond& c : b.conds) {
        if (!c.ref) continue;
        const double v = readRef(c.ref, c.index);
        if (v >= c.lo && v <= c.hi) shown = c.show;
        s << c.name << " = " << v << ", ";
    }
    s << (shown ? "shown" : "hidden");
    return s.str();
}

float AircraftLights::ratio(const AcfBeam& b)
{
    // Hidden by the OBJ: X-Plane applies show/hide in order, starting shown.
    bool shown = true;
    for (const AcfBeam::Cond& c : b.conds) {
        if (!c.ref) continue;
        const double v = readRef(c.ref, c.index);
        if (v >= c.lo && v <= c.hi) shown = c.show;
    }
    if (!shown) return 0;
    // A lamp the OBJ switches with its own datarefs is on whenever shown:
    // add-ons don't always move X-Plane's landing/taxi ratios for every lamp
    // (the 777's turnoff lights).
    // Only when a condition is about a light (not e.g. the gear).
    if (b.switched) return 1;
    float best = 0;
    for (const AcfBeam::Ratio& r : b.ratios) {
        if (!r.ref) continue;
        float v = 0;
        const XPLMDataTypeID t = XPLMGetDataRefTypes(r.ref);
        if (t & xplmType_FloatArray) XPLMGetDatavf(r.ref, &v, r.index, 1);
        else if (t & xplmType_IntArray) {
            int i = 0;
            XPLMGetDatavi(r.ref, &i, r.index, 1);
            v = static_cast<float>(i);
        } else if (t & xplmType_Float) v = XPLMGetDataf(r.ref);
        else if (t & xplmType_Double) v = static_cast<float>(XPLMGetDatad(r.ref));
        else if (t & xplmType_Int) v = static_cast<float>(XPLMGetDatai(r.ref));
        best = std::max(best, v);
    }
    return std::min(std::max(best, 0.0f), 1.0f);
}

const std::vector<AcfBeam>& AircraftLights::scan(int maxBeams, bool force)
{
    char file[512] = {0}, path[2048] = {0};
    XPLMGetNthAircraftModel(0, file, path);
    if (!force && path == scannedPath_ && maxBeams == scannedMax_) return beams_;
    scannedPath_ = path;
    scannedMax_ = maxBeams;
    beams_.clear();
    if (!path[0]) return beams_;
    xppLog("Reading the aircraft's lights from %s", path);

    // The .acf: the default CG (from the reference point, ft) and the objects
    // with their offsets (ft).
    const fs::path acf = fs::u8path(path);
    std::ifstream in(acf);
    std::map<int, std::string> objFile;
    std::map<int, Vec3> objOff;
    Vec3 cg;
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < 3 || line[0] != 'P' || line[1] != ' ') continue;
        std::istringstream ls(line.substr(2));
        std::string key;
        if (!(ls >> key)) continue;
        std::string rest;
        std::getline(ls, rest);
        rest.erase(0, rest.find_first_not_of(" \t"));
        while (!rest.empty() && (rest.back() == '\r' || rest.back() == ' ')) rest.pop_back();
        const double val = std::atof(rest.c_str());
        if (key == "acf/_cgY") cg.y = val * 0.3048;
        else if (key == "acf/_cgZ") cg.z = val * 0.3048;
        else if (key.rfind("_obja/", 0) == 0) {
            const int n = std::atoi(key.c_str() + 6);
            const std::string field = key.substr(key.find('/', 6) + 1);
            if (field == "_v10_att_file_stl") objFile[n] = rest;
            else if (field == "_v10_att_x_acf_prt_ref") objOff[n].x = val * 0.3048;
            else if (field == "_v10_att_y_acf_prt_ref") objOff[n].y = val * 0.3048;
            else if (field == "_v10_att_z_acf_prt_ref") objOff[n].z = val * 0.3048;
        }
    }

    // X-Plane's own figure for the default CG, if it has one (ft from the reference point).
    if (XPLMDataRef r = XPLMFindDataRef("sim/aircraft/weight/acf_cgY_original")) {
        const float v = XPLMGetDataf(r);
        if (v != 0) cg.y = v * 0.3048;
    }
    if (XPLMDataRef r = XPLMFindDataRef("sim/aircraft/weight/acf_cgZ_original")) {
        const float v = XPLMGetDataf(r);
        if (v != 0) cg.z = v * 0.3048;
    }

    std::vector<Found> found, generic;
    int lines = 0, objs = 0;
    const fs::path dir = acf.parent_path();
    for (const auto& o : objFile) {
        if (o.second.empty()) continue;
        std::error_code ec;
        fs::path p = dir / "objects" / fs::u8path(o.second);
        if (!fs::exists(p, ec)) p = dir / fs::u8path(o.second);
        if (!fs::exists(p, ec)) continue;
        ++objs;
        xppLog("  reading %s", o.second.c_str());
        readObj(p, objOff[o.first], cg, found, generic, lines);
    }

    // Merge lights that are one beam for the rain: duplicates (LODs, glow and
    // spill parts of one lamp) and neighbours pointing the same way.
    for (Found& f : found) f.dir = {f.dir.x / lenv(f.dir), f.dir.y / lenv(f.dir), f.dir.z / lenv(f.dir)};
    int genericAhead = 0;
    for (Found& f : generic) {
        f.dir = {f.dir.x / lenv(f.dir), f.dir.y / lenv(f.dir), f.dir.z / lenv(f.dir)};
        if (-f.dir.z < std::cos(kMaxAimDeg * kPi / 180)) continue;
        ++genericAhead;
        xppLog("  generic light %s at %.1f m right, %.1f m up, %.1f m ahead of the CG, aimed %.1f deg down and %.1f deg "
               "right, %s; parameters: %s",
               f.name.c_str(), f.pos.x, f.pos.y, -f.pos.z, -std::asin(std::max(-1.0, std::min(1.0, f.dir.y))) * 180 / kPi,
               std::atan2(f.dir.x, -f.dir.z) * 180 / kPi, f.ratio.name.c_str(), f.raw.c_str());
    }
    xppLog("  %d generic light(s) with a direction, %d aimed ahead (listed above; not used for rain yet)",
           static_cast<int>(generic.size()), genericAhead);
    for (const Found& f : found)
        xppLog("  light %s at %.1f m right, %.1f m ahead of the CG, aimed %.1f deg down and %.1f deg right, "
               "width %.4f, brightness from %s; parameters: %s; %s",
               f.name.c_str(), f.pos.x, -f.pos.z, -std::asin(std::max(-1.0, std::min(1.0, f.dir.y))) * 180 / kPi,
               std::atan2(f.dir.x, -f.dir.z) * 180 / kPi, f.rawWidth, f.ratio.name.c_str(), f.raw.c_str(),
               f.condText.empty() ? "always shown" : f.condText.c_str());
    // Only lights that light the scene, if there are any (the others are
    // glows seen from outside), and only ones aimed roughly ahead: landing
    // and taxi lights. Lights aimed sideways were glows on the 777.
    bool anySpill = false;
    for (const Found& f : found) anySpill |= f.spill;
    // A lamp's "_bb" part is the glow seen on the lamp (a wide cone); its
    // lighting part ("_pm", "_sp") gives the real beam. Leave the glow out
    // when the same lamp (same switch conditions) has a lighting part.
    auto isGlow = [](const Found& f) {
        const std::string n = lower(f.name);
        return n.size() > 3 && n.compare(n.size() - 3, 3, "_bb") == 0;
    };
    auto hasLightingTwin = [&](const Found& g) {
        for (const Found& f : found)
            if (!isGlow(f) && f.condText == g.condText && lenv(subv(f.pos, g.pos)) < 1.0) return true;
        return false;
    };
    std::vector<bool> drop(found.size(), false);
    int glows = 0, aside = 0;
    for (size_t i = 0; i < found.size(); ++i) {
        const Found& f = found[i];
        if ((anySpill && !f.spill) || (isGlow(f) && hasLightingTwin(f))) {
            drop[i] = true;
            ++glows;
        } else if (-f.dir.z < std::cos(kMaxAimDeg * kPi / 180)) {
            drop[i] = true;
            ++aside;
        }
    }
    {
        std::vector<Found> kept;
        for (size_t i = 0; i < found.size(); ++i)
            if (!drop[i]) kept.push_back(found[i]);
        found.swap(kept);
    }
    if (glows || aside)
        xppLog("  left out: %d glow part(s) of lamps, %d light(s) aimed more than %.0f deg off the nose", glows, aside,
               kMaxAimDeg);
    for (const Found& f : found) {
        AcfBeam* into = nullptr;
        for (AcfBeam& b : beams_)
            // Only lights on the same switch: each beam turns on with its own light.
            if (b.taxi == f.taxi && b.ratios.size() == 1 && b.ratios[0].same(f.ratio) && b.condText == f.condText &&
                dotv(b.dir, f.dir) > std::cos(8 * kPi / 180) && lenv(subv(b.pos, f.pos)) < 4)
                into = &b;
        if (!into) {
            AcfBeam b;
            b.pos = f.pos;
            b.dir = f.dir;
            b.halfDeg = f.half;
            b.taxi = f.taxi;
            b.ratios.push_back(f.ratio);
            b.conds = f.conds;
            b.condText = f.condText;
            b.cd = f.cd;
            {
                const std::string t = lower(f.condText);
                b.switched = t.find("light") != std::string::npos && t.find("not found") == std::string::npos;
            }
            beams_.push_back(b);
            continue;
        }
        const double n = into->lights;
        into->pos = {(into->pos.x * n + f.pos.x) / (n + 1), (into->pos.y * n + f.pos.y) / (n + 1),
                     (into->pos.z * n + f.pos.z) / (n + 1)};
        Vec3 d = {into->dir.x * n + f.dir.x, into->dir.y * n + f.dir.y, into->dir.z * n + f.dir.z};
        into->dir = {d.x / lenv(d), d.y / lenv(d), d.z / lenv(d)};
        into->halfDeg = std::max(into->halfDeg, f.half);
        into->lights += 1;
        into->cd = std::max(into->cd, f.cd);

    }
    // Landing lights first, then the most lamps.
    std::stable_sort(beams_.begin(), beams_.end(), [](const AcfBeam& a, const AcfBeam& b) {
        return a.taxi != b.taxi ? !a.taxi : a.lights > b.lights;
    });
    const int total = static_cast<int>(beams_.size());
    if (total > maxBeams) beams_.resize(std::max(maxBeams, 0));

    xppLog("Aircraft lights (%s): %d landing/taxi light lines in %d object(s), %d usable, as %d beam(s)%s; "
           "default CG %.2f m up, %.2f m aft of the reference point",
           file, lines, objs, static_cast<int>(found.size()), total,
           total > maxBeams ? " (only the first are used)" : "", cg.y, cg.z);
    for (size_t i = 0; i < beams_.size(); ++i) {
        const AcfBeam& b = beams_[i];
        xppLog("  beam %d: %s, %d lamp(s) at %.1f m right, %.1f m up, %.1f m ahead of the CG, aimed %.1f deg down "
               "and %.1f deg right, %.1f deg half-angle, %.0f cd, on with %s",
               static_cast<int>(i), b.taxi ? "taxi" : "landing", b.lights, b.pos.x, b.pos.y, -b.pos.z,
               -std::asin(std::max(-1.0, std::min(1.0, b.dir.y))) * 180 / kPi,
               std::atan2(b.dir.x, -b.dir.z) * 180 / kPi, b.halfDeg, b.cd, b.sources().c_str());
    }
    for (const Found& f : found) {
        if (f.rawWidth < 0) continue;
        xppLog("  (light width parameter as read: %.4f)", f.rawWidth);
        break;
    }
    return beams_;
}
