#include "aircraft_lights.h"

#include "log.h"

#include "XPLMPlanes.h"
#include "XPLMUtilities.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;

namespace {

const double kPi = 3.14159265358979323846;
const double kMaxAimDeg = 50; // landing, taxi and turnoff lights aim at most this far off the nose

double clampUnit(double v) { return std::min(std::max(v, 0.0), 1.0); }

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

// The aircraft's surfaces seen from above, for finding where water drips
// off: a grid over x (span) and z (length) around the CG holding the lowest
// surface point in each cell (aircraft frame, m).
struct Grid {
    static constexpr double kCx = 0.5, kCz = 0.25; // cell size across and along (m)
    static constexpr double kX0 = -50, kZ0 = -60;  // covers x -50..50 m, z -60..60 m from the CG
    static constexpr int kNx = 200, kNz = 480;
    std::vector<float> minY = std::vector<float>(static_cast<size_t>(kNx * kNz), kEmpty);
    std::vector<float> maxY = std::vector<float>(static_cast<size_t>(kNx * kNz), -kEmpty); // the top surface
    double lowest = 1e9; // the lowest point of all (the wheels)
    long tris = 0;
    static constexpr float kEmpty = 1e30f;

    bool has(int i, int k) const { return minY[static_cast<size_t>(i * kNz + k)] < kEmpty; }
    float y(int i, int k) const { return minY[static_cast<size_t>(i * kNz + k)]; }
    float top(int i, int k) const { return maxY[static_cast<size_t>(i * kNz + k)]; }
    static int col(double x) { return static_cast<int>(std::floor((x - kX0) / kCx)); }
    static int row(double z) { return static_cast<int>(std::floor((z - kZ0) / kCz)); }
    void mark(int i, int k, double y)
    {
        if (i < 0 || i >= kNx || k < 0 || k >= kNz) return;
        float& c = minY[static_cast<size_t>(i * kNz + k)];
        c = std::min(c, static_cast<float>(y));
        float& t = maxY[static_cast<size_t>(i * kNz + k)];
        t = std::max(t, static_cast<float>(y));
    }
    void point(const Vec3& p)
    {
        const int i = static_cast<int>(std::floor((p.x - kX0) / kCx)), k = static_cast<int>(std::floor((p.z - kZ0) / kCz));
        if (i < 0 || i >= kNx || k < 0 || k >= kNz) return;
        mark(i, k, p.y);
        lowest = std::min(lowest, p.y);
    }
    // Marks the cells a triangle covers seen from above, with its height there.
    void triangle(const Vec3& a, const Vec3& b, const Vec3& c)
    {
        ++tris;
        point(a);
        point(b);
        point(c);
        const double d = (b.x - a.x) * (c.z - a.z) - (c.x - a.x) * (b.z - a.z);
        if (std::fabs(d) < 1e-6) return; // edge-on from above (a wall): its corners are enough
        const int i0 = static_cast<int>(std::floor((std::min({a.x, b.x, c.x}) - kX0) / kCx));
        const int i1 = static_cast<int>(std::floor((std::max({a.x, b.x, c.x}) - kX0) / kCx));
        const int k0 = static_cast<int>(std::floor((std::min({a.z, b.z, c.z}) - kZ0) / kCz));
        const int k1 = static_cast<int>(std::floor((std::max({a.z, b.z, c.z}) - kZ0) / kCz));
        if (i1 - i0 > kNx || k1 - k0 > kNz) return; // nonsense (or a huge ground plane)
        for (int i = std::max(i0, 0); i <= std::min(i1, kNx - 1); ++i)
            for (int k = std::max(k0, 0); k <= std::min(k1, kNz - 1); ++k) {
                const double x = kX0 + (i + 0.5) * kCx, z = kZ0 + (k + 0.5) * kCz;
                const double u = ((b.x - x) * (c.z - z) - (c.x - x) * (b.z - z)) / d;
                const double v = ((c.x - x) * (a.z - z) - (a.x - x) * (c.z - z)) / d;
                const double w = 1 - u - v;
                if (u < 0 || v < 0 || w < 0) continue;
                mark(i, k, u * a.y + v * b.y + w * c.y);
            }
    }
};

// One aircraft object's part of the snow shell, as read: its animation
// blocks in order (copied line for line, so the shell moves with the
// model), with the upward-facing triangles where the model draws them.
struct ShellItem {
    int kind;         // 0 = an ANIM line, 1 = a nested ANIM_begin block, 2 = triangles
    std::string line; // kind 0
    int child = -1;   // kind 1: the block's node
    int group = -1;   // kind 2: the triangles' group
};
struct ShellNode {
    std::vector<ShellItem> items;
};
struct ShellTri {
    int v[3];         // vertices in the object's pool
    int group;
    Vec3 centre;      // as drawn now, aircraft frame from the CG (m)
    float ny, nz;     // the face's normal as drawn now: up and aft components
    float area;
};
struct ShellObj {
    Vec3 offset; // the object's origin from the CG
    std::vector<ShellNode> nodes = std::vector<ShellNode>(1); // node 0: the whole object
    std::vector<int> stack = {0};
    std::vector<ShellTri> tris;
    int groups = 0;
    std::vector<float> vt; // the object's vertex pool: x y z nx ny nz each
    int lod = 0;           // ATTR_LODs seen: only the first (most detailed) is used
    std::vector<Xf> groupXf; // each group's animation as drawn when read (object frame)
    // The triangle group to add to: the open block's last item, if that is
    // triangles (no ANIM line since, so the same transform).
    int group(const Xf& x)
    {
        ShellNode& n = nodes[stack.back()];
        if (n.items.empty() || n.items.back().kind != 2) {
            n.items.push_back({2, "", -1, groups++});
            groupXf.push_back(x);
        }
        return n.items.back().group;
    }
};

// Whether geometry in the open ANIM blocks shows now (their ANIM_show /
// ANIM_hide at the datarefs' current values): hidden props such as stairs or
// ground equipment must not drip.
bool shownNow(const std::vector<std::vector<std::pair<AcfBeam::Cond, std::string>>>& anims)
{
    for (const auto& level : anims)
        for (const auto& c : level) {
            if (!c.first.ref) continue;
            const double v = readRef(c.first.ref, c.first.index);
            const bool in = v >= c.first.lo && v <= c.first.hi;
            if (c.first.show != in) return false;
        }
    return true;
}

// The places water drips from, found in the grid: in each strip across the
// span (outside the fuselage) the aft end of every surface is a trailing
// edge, which sheds what drains off the surface ahead of it; strips next to
// each other join into edges. Along the fuselage, water runs down the sides
// and drips off the belly.
std::vector<DripEdge> findDrips(const Grid& g, double& fuselageHalfWidth)
{
    struct Run { int k0, k1; }; // cells k0..k1 (k1 the aft end)
    auto runs = [&](int i) {
        std::vector<Run> out;
        int start = -1, last = -1;
        for (int k = 0; k < Grid::kNz; ++k) {
            if (!g.has(i, k)) continue;
            if (start >= 0 && k - last > 2) { // more than one empty cell: a new surface
                out.push_back({start, last});
                start = -1;
            }
            if (start < 0) start = k;
            last = k;
        }
        if (start >= 0) out.push_back({start, last});
        return out;
    };
    auto longest = [&](int i) {
        int n = 0;
        for (const Run& r : runs(i)) n = std::max(n, r.k1 - r.k0 + 1);
        return n;
    };

    // The fuselage: the strips around the centre whose longest surface is
    // nearly as long as the centre's.
    const int c0 = static_cast<int>(std::floor(-Grid::kX0 / Grid::kCx)); // x 0 .. 0.5
    const int centreLen = std::max(longest(c0 - 1), longest(c0));
    int right = c0, left = c0 - 1;
    while (right + 1 < Grid::kNx && centreLen > 0 && longest(right + 1) >= 0.6 * centreLen) ++right;
    while (left - 1 >= 0 && centreLen > 0 && longest(left - 1) >= 0.6 * centreLen) --left;
    fuselageHalfWidth = 0.5 * (right - left + 1) * Grid::kCx;

    std::vector<DripEdge> out;
    const double xAt0 = Grid::kX0 + 0.5 * Grid::kCx;
    auto zOf = [](int k) { return Grid::kZ0 + (k + 0.5) * Grid::kCz; };

    // Trailing edges, each side outward from the fuselage.
    struct Pt { double x, y, z, area; };
    for (int side = 0; side < 2; ++side) {
        struct Chain { std::vector<Pt> pts; int lastCol; };
        std::vector<Chain> chains;
        const int step = side == 0 ? 1 : -1;
        for (int i = side == 0 ? right + 1 : left - 1; i >= 0 && i < Grid::kNx; i += step) {
            for (const Run& r : runs(i)) {
                const Pt p = {xAt0 + i * Grid::kCx, g.y(i, r.k1), zOf(r.k1) + 0.5 * Grid::kCz,
                              (r.k1 - r.k0 + 1) * Grid::kCz * Grid::kCx};
                if (p.y < g.lowest + 0.3) continue; // a wheel on the ground
                Chain* best = nullptr;
                for (Chain& ch : chains) {
                    if (std::abs(i - ch.lastCol) > 2) continue; // a strip may be skipped (flap fairings)
                    const Pt& q = ch.pts.back();
                    if (std::fabs(q.z - p.z) <= 0.75 * std::abs(i - ch.lastCol) && std::fabs(q.y - p.y) <= 0.5) best = &ch;
                }
                if (best) {
                    best->pts.push_back(p);
                    best->lastCol = i;
                } else {
                    chains.push_back({{p}, i});
                }
            }
        }
        // Straight pieces of at most 8 m along each chain.
        for (const Chain& ch : chains)
            for (size_t s = 0; s < ch.pts.size(); s += 16) {
                const size_t e = std::min(s + 15, ch.pts.size() - 1);
                DripEdge d;
                d.a = {ch.pts[s].x - 0.5 * step * Grid::kCx, ch.pts[s].y, ch.pts[s].z};
                d.b = {ch.pts[e].x + 0.5 * step * Grid::kCx, ch.pts[e].y, ch.pts[e].z};
                for (size_t j = s; j <= e; ++j) d.area += ch.pts[j].area;
                out.push_back(d);
            }
    }

    // The belly: the centre strips' lowest line, in pieces of 5 m, each end
    // at the height most of the belly within 1.5 m has (the upper quartile:
    // a wheel or antenna there doesn't count).
    {
        int k0 = -1, k1 = -1;
        for (int i : {c0 - 1, c0})
            for (const Run& r : runs(i))
                if (r.k1 - r.k0 > k1 - k0) {
                    k0 = r.k0;
                    k1 = r.k1;
                }
        auto bellyY = [&](int k) {
            float y = Grid::kEmpty;
            for (int i : {c0 - 1, c0})
                if (g.has(i, k)) y = std::min(y, g.y(i, k));
            return y;
        };
        auto heightNear = [&](int k) {
            std::vector<float> ys;
            for (int j = std::max(k - 6, k0); j <= std::min(k + 6, k1); ++j)
                if (bellyY(j) < Grid::kEmpty) ys.push_back(bellyY(j));
            if (ys.empty()) return 0.0;
            std::nth_element(ys.begin(), ys.begin() + ys.size() * 3 / 4, ys.end());
            return static_cast<double>(ys[ys.size() * 3 / 4]);
        };
        const int piece = static_cast<int>(5.0 / Grid::kCz);
        for (int k = k0; k0 >= 0 && k + piece / 2 <= k1; k += piece) {
            const int e = std::min(k + piece, k1);
            DripEdge d;
            d.belly = true;
            d.a = {0, heightNear(k), zOf(k)};
            d.b = {0, heightNear(e), zOf(e)};
            d.area = fuselageHalfWidth * (e - k) * Grid::kCz;
            if (std::min(d.a.y, d.b.y) > g.lowest + 0.3) out.push_back(d);
        }
    }
    std::sort(out.begin(), out.end(), [](const DripEdge& a, const DripEdge& b) { return a.area > b.area; });
    return out;
}

// Reads an OBJ's lights and, if geo is given, its triangles (as drawn now:
// animated, hidden parts left out), relative to the CG; if shell is given,
// also its animation blocks and upward-facing triangles for the snow shell.
// A wiper's animation as read (see readObj): finished at its block's end.
struct WiperRead {
    bool open = false;
    size_t level = 0; // the ANIM_begin depth of its block
    WiperDef d;
    double minR = 1e9;
    std::vector<Vec3> perps; // its points from the axis
};

// A wiper animation's angle for a dataref value.
double wiperKeyed(const WiperDef& w, double v) { return keyed(w.keys, v, lerpD); }

void readObj(const fs::path& file, const Vec3& offset, const Vec3& cg, std::vector<Found>& out,
             std::vector<Found>& generic, int& lines, Grid* geo, ShellObj* shell, std::vector<WiperDef>* wipers)
{
    // Windshield wipers: a rotation on a dataref named like "wiper", in an
    // ANIM_begin block; the triangles in that block are the arm and blade.
    WiperRead wr;
    auto startWiper = [&](const Xf& before, Vec3 axis, const std::string& ref,
                          std::vector<std::pair<double, double>> keys, size_t level) {
        if (!wipers || wr.open || level == 0 || lower(ref).find("wiper") == std::string::npos) return;
        std::sort(keys.begin(), keys.end());
        if (keys.size() < 2) return;
        const Vec3 ax = before.dir(axis);
        const double n = lenv(ax);
        if (n < 1e-9) return;
        wr = WiperRead();
        wr.open = true;
        wr.level = level;
        const Vec3 p = before.point({0, 0, 0});
        wr.d.pivot = {p.x + offset.x - cg.x, p.y + offset.y - cg.y, p.z + offset.z - cg.z};
        wr.d.axis = {ax.x / n, ax.y / n, ax.z / n};
        wr.d.ref = ref;
        wr.d.keys = keys;
        wr.d.a0 = wiperKeyed(wr.d, objRef(ref));
        wr.d.aMin = wr.d.aMax = keys.front().second;
        for (const auto& k : keys) {
            wr.d.aMin = std::min(wr.d.aMin, k.second);
            wr.d.aMax = std::max(wr.d.aMax, k.second);
        }
    };
    auto wiperPoint = [&](const Vec3& p) {
        const Vec3 q = subv(p, wr.d.pivot);
        const double h = dotv(q, wr.d.axis);
        const Vec3 perp = {q.x - wr.d.axis.x * h, q.y - wr.d.axis.y * h, q.z - wr.d.axis.z * h};
        const double r = lenv(perp);
        wr.minR = std::min(wr.minR, r);
        wr.d.tip = std::max(wr.d.tip, r);
        if (wr.perps.size() < 200000) wr.perps.push_back(perp);
    };
    auto endWiper = [&](size_t level) {
        if (!wr.open || level >= wr.level) return;
        wr.open = false;
        if (wr.d.tip <= 0) return;
        // The blade's direction: the middle of its outer part.
        Vec3 s = {0, 0, 0};
        for (const Vec3& q : wr.perps)
            if (lenv(q) >= 0.8 * wr.d.tip) s = {s.x + q.x, s.y + q.y, s.z + q.z};
        const double n = lenv(s);
        if (n <= 0) return;
        wr.d.e1 = {s.x / n, s.y / n, s.z / n};
        wr.d.inner = std::max(wr.minR, 0.25 * wr.d.tip);
        wipers->push_back(wr.d);
    };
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
    // The geometry: the vertex and index pools, then TRIS commands that draw
    // from them (parsed by hand: big models have millions of these lines).
    // Vertices: x y z nx ny nz each (the shell keeps the pool to write from).
    std::vector<float> localVt;
    std::vector<float>& vt = shell ? shell->vt : localVt;
    std::vector<int> idx;
    auto word = [](const char* s, const char* w) {
        const size_t n = std::strlen(w);
        return std::strncmp(s, w, n) == 0 && (s[n] == ' ' || s[n] == '\t' || s[n] == '\0' || s[n] == '\r');
    };
    while (std::getline(in, line)) {
        if (geo) {
            const char* s = line.c_str();
            while (*s == ' ' || *s == '\t') ++s;
            if (word(s, "VT")) {
                char* e = const_cast<char*>(s + 2);
                for (int j = 0; j < 6; ++j) vt.push_back(static_cast<float>(std::strtod(e, &e)));
                continue;
            }
            if (shell && s[0] == 'A') {
                // The animation blocks, mirrored for the shell.
                if (word(s, "ANIM_begin")) {
                    shell->nodes.emplace_back();
                    const int n = static_cast<int>(shell->nodes.size()) - 1;
                    shell->nodes[shell->stack.back()].items.push_back({1, "", n, -1});
                    shell->stack.push_back(n);
                } else if (word(s, "ANIM_end")) {
                    if (shell->stack.size() > 1) shell->stack.pop_back();
                } else if (std::strncmp(s, "ANIM_", 5) == 0) {
                    std::string l = s;
                    while (!l.empty() && (l.back() == '\r' || l.back() == ' ' || l.back() == '\t')) l.pop_back();
                    shell->nodes[shell->stack.back()].items.push_back({0, l, -1, -1});
                } else if (word(s, "ATTR_LOD")) {
                    ++shell->lod;
                }
            }
            if (word(s, "IDX10") || word(s, "IDX")) {
                char* e = const_cast<char*>(s + (s[3] == '1' ? 5 : 3));
                for (int j = 0; j < 10; ++j) {
                    char* before = e;
                    const long v = std::strtol(e, &e, 10);
                    if (e == before) break;
                    idx.push_back(static_cast<int>(v));
                }
                continue;
            }
            if (word(s, "TRIS")) {
                char* e = const_cast<char*>(s + 4);
                const long off = std::strtol(e, &e, 10), count = std::strtol(e, &e, 10);
                if (off < 0 || count <= 0 || off + count > static_cast<long>(idx.size()) || !shownNow(anims)) continue;
                const Xf& x = xf.back();
                auto vertex = [&](int n) {
                    if (n < 0 || static_cast<size_t>(6 * n + 5) >= vt.size()) return Vec3{0, 1e9, 0};
                    const Vec3 p = x.point({vt[6 * n], vt[6 * n + 1], vt[6 * n + 2]});
                    return Vec3{p.x + offset.x - cg.x, p.y + offset.y - cg.y, p.z + offset.z - cg.z};
                };
                // (No snow on the wipers themselves: they move.)
                const bool forShell = shell && shell->lod <= 1 && !wr.open;
                const int group = forShell ? shell->group(x) : -1;
                for (long j = off; j + 2 < off + count; j += 3) {
                    const Vec3 a = vertex(idx[j]), b = vertex(idx[j + 1]), c = vertex(idx[j + 2]);
                    if (a.y > 1e8 || b.y > 1e8 || c.y > 1e8) continue;
                    geo->triangle(a, b, c);
                    if (wr.open) {
                        wiperPoint(a);
                        wiperPoint(b);
                        wiperPoint(c);
                    }
                    if (!forShell) continue;
                    // The face as drawn now: facing up (by the model's own
                    // normals; the winding only if it has none), not tiny.
                    const Vec3 e1 = {b.x - a.x, b.y - a.y, b.z - a.z}, e2 = {c.x - a.x, c.y - a.y, c.z - a.z};
                    Vec3 n = {e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
                    const double twice = lenv(n);
                    if (twice < 4e-4) continue; // under 2 cm2
                    n = {n.x / twice, n.y / twice, n.z / twice};
                    Vec3 vn = {0, 0, 0};
                    for (int q = 0; q < 3; ++q) {
                        const int vi = idx[j + q];
                        vn = {vn.x + vt[6 * vi + 3], vn.y + vt[6 * vi + 4], vn.z + vt[6 * vi + 5]};
                    }
                    vn = x.dir(vn);
                    if (lenv(vn) > 0.1 && dotv(vn, n) < 0) n = {-n.x, -n.y, -n.z};
                    if (n.y < 0.2) continue; // (the exact limit is applied later)
                    ShellTri t;
                    t.v[0] = idx[j];
                    t.v[1] = idx[j + 1];
                    t.v[2] = idx[j + 2];
                    t.group = group;
                    t.centre = {(a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3};
                    t.ny = static_cast<float>(n.y);
                    t.nz = static_cast<float>(n.z);
                    t.area = static_cast<float>(0.5 * twice);
                    shell->tris.push_back(t);
                }
                continue;
            }
        }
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
            endWiper(anims.size());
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
            if (v2 != v1) startWiper(xf.back(), {ax, ay, az}, ref, {{v1, r1}, {v2, r2}}, anims.size());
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
            startWiper(xf.back(), rotAxis, keyRef, rotKeys, anims.size());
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

// ------------------------------------------------------------- snow shell

const int kShellFormat = 2;  // change when the shell files change, so old ones aren't reused
const int kShellBuckets = 8; // coverage steps

// Smooth value noise, about 1.5 m across: where snow lies first.
double hash3(int x, int y, int z)
{
    uint32_t h = static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u ^
                 static_cast<uint32_t>(z) * 83492791u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return (h & 0xffffffu) / static_cast<double>(0xffffffu);
}
double noise3(const Vec3& p)
{
    const double x = p.x / 1.5, y = p.y / 1.5, z = p.z / 1.5;
    const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y)),
              iz = static_cast<int>(std::floor(z));
    auto s = [](double t) { return t * t * (3 - 2 * t); };
    const double fx = s(x - ix), fy = s(y - iy), fz = s(z - iz);
    double r = 0;
    for (int c = 0; c < 8; ++c) {
        const int dx = c & 1, dy = (c >> 1) & 1, dz = (c >> 2) & 1;
        r += hash3(ix + dx, iy + dy, iz + dz) * (dx ? fx : 1 - fx) * (dy ? fy : 1 - fy) * (dz ? fz : 1 - fz);
    }
    return r;
}

// Which of an object's candidate faces get snow: facing up enough, open to
// the sky (nothing of the aircraft above them: leaves out the cabin and
// cockpit inside), and not too small (minArea).
bool shellKeeps(const ShellTri& t, const Grid& g, double minUp, double minArea)
{
    if (t.ny < minUp || t.area < minArea) return false;
    const int i = Grid::col(t.centre.x), k = Grid::row(t.centre.z);
    if (i < 0 || i >= Grid::kNx || k < 0 || k >= Grid::kNz) return false;
    // A sloping face's middle lies below the top of its cell.
    const double slope = std::sqrt(std::max(0.0, 1.0 - t.ny * t.ny)) / std::max(static_cast<double>(t.ny), 0.2);
    return t.centre.y >= g.top(i, k) - (0.12 + 0.5 * slope);
}

// Which windshield cell a point on the glass is in (see kWsCells): in the
// strip of a wiper's sweep it lies in, or that wiper's unwiped cell when it
// is near a wiper (within 0.3 m of the plane the blade sweeps, out to 0.5 m
// past its reach) but outside the sweep; -1 when not near a wiper.
int windshieldCell(const Vec3& c, const std::vector<WiperDef>& ws)
{
    int best = -1;
    double bestR = 1e9;
    for (size_t w = 0; w < ws.size(); ++w) {
        const WiperDef& d = ws[w];
        const Vec3 q = subv(c, d.pivot);
        const double h = dotv(q, d.axis);
        if (std::fabs(h) > 0.3) continue;
        const Vec3 perp = {q.x - d.axis.x * h, q.y - d.axis.y * h, q.z - d.axis.z * h};
        const double r = lenv(perp);
        if (r > d.tip + 0.5) continue;
        // The blade at angle A points along e1 turned by A - a0 about the axis.
        const Vec3 e2 = {d.axis.y * d.e1.z - d.axis.z * d.e1.y, d.axis.z * d.e1.x - d.axis.x * d.e1.z,
                         d.axis.x * d.e1.y - d.axis.y * d.e1.x};
        double a = d.a0 + std::atan2(dotv(perp, e2), dotv(perp, d.e1)) * 180 / kPi;
        const double mid = 0.5 * (d.aMin + d.aMax);
        while (a > mid + 180) a -= 360;
        while (a < mid - 180) a += 360;
        if (r >= d.inner && r <= d.tip && a >= d.aMin && a <= d.aMax) {
            const int bin = std::min(kWiperStrips - 1, static_cast<int>((a - d.aMin) / std::max(d.aMax - d.aMin, 1e-6) *
                                                                         kWiperStrips));
            return static_cast<int>(w) * kWsCellsPerWiper + std::max(bin, 0);
        }
        if (r < bestR) {
            bestR = r;
            best = static_cast<int>(w) * kWsCellsPerWiper + kWiperStrips;
        }
    }
    return best;
}

// Writes one object's shell OBJ: its kept faces, lifted thick along their
// normals, inside the object's own animation blocks; each face shows once
// the coverage dataref reaches its threshold (flat tops first, patchy by
// the noise). Faces at the front facing forward (the nose and windscreen)
// are hidden in cockpit and cabin views (inside dataref). Faces on the
// windshield by a wiper are cut into pieces of about 12 cm, each shown by
// its cell's dataref (xpparticles/shell/wsN, wiped clear at run time), from
// both sides (seen from the cockpit too). Returns the faces written.
long writeShellObj(const ShellObj& so, const Grid& g, const ShellOptions& o, double minArea, double frontZ,
                   double frontLen, double halfWidth, const std::vector<WiperDef>& wipers, const fs::path& path)
{
    // Per group: (face, or -1 - piece, key). Key: bucket*2 + hide, or for
    // the windshield 1000 + cell*kShellBuckets + bucket.
    std::vector<std::vector<std::pair<int, int>>> byGroup(static_cast<size_t>(so.groups));
    struct Piece {
        float v[3][6]; // x y z nx ny nz, object frame
    };
    std::vector<Piece> pieces;
    long kept = 0;
    auto lerp6 = [](const float* a, const float* b, const float* c, double u, double v, float* out) {
        for (int q = 0; q < 6; ++q) out[q] = static_cast<float>(a[q] + (b[q] - a[q]) * u + (c[q] - a[q]) * v);
    };
    for (size_t i = 0; i < so.tris.size(); ++i) {
        const ShellTri& t = so.tris[i];
        if (t.group < 0) continue;
        // On the windshield: steeper glass too, and never left out for size.
        if (!wipers.empty() && windshieldCell(t.centre, wipers) >= 0 &&
            shellKeeps(t, g, std::min(o.minUp, 0.25), 0)) {
            const float* a = &so.vt[static_cast<size_t>(6 * t.v[0])];
            const float* b = &so.vt[static_cast<size_t>(6 * t.v[1])];
            const float* c = &so.vt[static_cast<size_t>(6 * t.v[2])];
            auto edge = [](const float* p, const float* q) {
                return std::sqrt((p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]));
            };
            const double longest = std::max({edge(a, b), edge(b, c), edge(c, a)});
            const int n = std::min(24, std::max(1, static_cast<int>(std::ceil(longest / 0.12))));
            const Xf& x = so.groupXf[static_cast<size_t>(t.group)];
            for (int u = 0; u < n; ++u)
                for (int v = 0; v + u < n; ++v)
                    for (int up = 0; up < 2; ++up) {
                        if (up == 1 && u + v + 1 >= n) continue;
                        // Corners in steps of 1/n along a->b (u) and a->c (v).
                        const int cu[2][3] = {{u, u + 1, u}, {u + 1, u + 1, u}};
                        const int cv[2][3] = {{v, v, v + 1}, {v, v + 1, v + 1}};
                        Piece pc;
                        for (int q = 0; q < 3; ++q)
                            lerp6(a, b, c, static_cast<double>(cu[up][q]) / n, static_cast<double>(cv[up][q]) / n, pc.v[q]);
                        const Vec3 local = {(pc.v[0][0] + pc.v[1][0] + pc.v[2][0]) / 3.0,
                                            (pc.v[0][1] + pc.v[1][1] + pc.v[2][1]) / 3.0,
                                            (pc.v[0][2] + pc.v[1][2] + pc.v[2][2]) / 3.0};
                        const Vec3 p = x.point(local);
                        const Vec3 centre = {p.x + so.offset.x, p.y + so.offset.y, p.z + so.offset.z};
                        int cell = windshieldCell(centre, wipers);
                        if (cell < 0) {
                            // A piece farther out on the glass: its wiper's unwiped cell.
                            cell = windshieldCell(t.centre, wipers);
                            cell = cell / kWsCellsPerWiper * kWsCellsPerWiper + kWiperStrips;
                        }
                        // Lumpy at about 25 cm, so it builds and wipes unevenly.
                        const double th = std::min(0.05 + 0.5 * noise3({centre.x * 6, centre.y * 6, centre.z * 6}), 0.97);
                        const int bucket = std::min(kShellBuckets - 1, static_cast<int>(th * kShellBuckets));
                        pieces.push_back(pc);
                        byGroup[static_cast<size_t>(t.group)].push_back(
                            {-static_cast<int>(pieces.size()), 1000 + cell * kShellBuckets + bucket});
                    }
            ++kept;
            continue;
        }
        if (!shellKeeps(t, g, o.minUp, minArea)) continue;
        const double steep = clampUnit((1.0 - t.ny) / std::max(1.0 - o.minUp, 0.05));
        const double th = std::min(std::max(0.04 + 0.5 * steep + 0.4 * (noise3(t.centre) - 0.5) + 0.2 * steep * steep, 0.02), 0.97);
        const int bucket = std::min(kShellBuckets - 1, static_cast<int>(th * kShellBuckets));
        const bool hide = t.nz < -0.2 && t.centre.z < frontZ + 0.25 * frontLen && std::fabs(t.centre.x) < halfWidth + 0.5;
        byGroup[static_cast<size_t>(t.group)].push_back({static_cast<int>(i), bucket * 2 + (hide ? 1 : 0)});
        ++kept;
    }
    if (kept == 0) return 0;

    // Which blocks hold kept faces (children come after their parents).
    std::vector<char> has(so.nodes.size(), 0);
    for (size_t n = so.nodes.size(); n-- > 0;)
        for (const ShellItem& it : so.nodes[n].items)
            if ((it.kind == 1 && has[static_cast<size_t>(it.child)]) ||
                (it.kind == 2 && !byGroup[static_cast<size_t>(it.group)].empty()))
                has[n] = 1;

    std::vector<int> remap(so.vt.size() / 6, -1);
    std::vector<float> vt;
    std::vector<int> idx;
    std::ostringstream cmds;
    cmds.setf(std::ios::fixed);
    cmds.precision(4);
    auto push = [&](const float* s) {
        double nx = s[3], ny = s[4], nz = s[5];
        const double nl = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (nl < 0.1) {
            nx = 0;
            ny = 1;
            nz = 0;
        } else {
            nx /= nl;
            ny /= nl;
            nz /= nl;
        }
        const float out[8] = {static_cast<float>(s[0] + nx * o.thick), static_cast<float>(s[1] + ny * o.thick),
                              static_cast<float>(s[2] + nz * o.thick), static_cast<float>(nx), static_cast<float>(ny),
                              static_cast<float>(nz), static_cast<float>((s[0] + so.offset.x) * 0.5),
                              static_cast<float>((s[2] + so.offset.z) * 0.5)};
        vt.insert(vt.end(), out, out + 8);
        return static_cast<int>(vt.size() / 8 - 1);
    };
    auto vertex = [&](int v) {
        if (remap[static_cast<size_t>(v)] < 0) remap[static_cast<size_t>(v)] = push(&so.vt[static_cast<size_t>(6 * v)]);
        return remap[static_cast<size_t>(v)];
    };
    std::vector<std::pair<int, int>> sorted;
    std::function<void(int)> emit = [&](int n) {
        for (const ShellItem& it : so.nodes[static_cast<size_t>(n)].items) {
            if (it.kind == 0) {
                cmds << it.line << "\n";
            } else if (it.kind == 1) {
                if (!has[static_cast<size_t>(it.child)]) continue;
                cmds << "ANIM_begin\n";
                emit(it.child);
                cmds << "ANIM_end\n";
            } else {
                sorted = byGroup[static_cast<size_t>(it.group)];
                if (sorted.empty()) continue;
                std::stable_sort(sorted.begin(), sorted.end(),
                                 [](const std::pair<int, int>& a, const std::pair<int, int>& b) { return a.second < b.second; });
                for (size_t s = 0; s < sorted.size();) {
                    const int key = sorted[s].second;
                    const size_t start = idx.size();
                    for (; s < sorted.size() && sorted[s].second == key; ++s) {
                        const int f = sorted[s].first;
                        if (f >= 0) {
                            const ShellTri& t = so.tris[static_cast<size_t>(f)];
                            for (int q = 0; q < 3; ++q) idx.push_back(vertex(t.v[q]));
                        } else {
                            const Piece& pc = pieces[static_cast<size_t>(-f - 1)];
                            for (int q = 0; q < 3; ++q) idx.push_back(push(pc.v[q]));
                        }
                    }
                    if (key >= 1000) {
                        const int cell = (key - 1000) / kShellBuckets, bucket = (key - 1000) % kShellBuckets;
                        cmds << "ATTR_no_cull\nANIM_begin\nANIM_show " << (bucket + 0.5) / kShellBuckets
                             << " 2 xpparticles/shell/ws" << cell << "\n";
                        cmds << "TRIS " << start << " " << (idx.size() - start) << "\nANIM_end\nATTR_cull\n";
                        continue;
                    }
                    const int bucket = key / 2;
                    cmds << "ANIM_begin\nANIM_show " << (bucket + 0.5) / kShellBuckets
                         << " 2 xpparticles/shell/coverage\n";
                    if (key & 1) cmds << "ANIM_hide 0.5 2 xpparticles/shell/inside\n";
                    cmds << "TRIS " << start << " " << (idx.size() - start) << "\nANIM_end\n";
                }
            }
        }
    };
    emit(0);

    std::ofstream out(path, std::ios::trunc);
    out.setf(std::ios::fixed);
    out << "I\n800\nOBJ\n\nTEXTURE " << o.texture << "\nPOINT_COUNTS " << vt.size() / 8 << " 0 0 " << idx.size()
        << "\n\n";
    char buf[256];
    for (size_t i = 0; i < vt.size(); i += 8) {
        std::snprintf(buf, sizeof(buf), "VT %.4f %.4f %.4f %.3f %.3f %.3f %.3f %.3f\n", vt[i], vt[i + 1], vt[i + 2],
                      vt[i + 3], vt[i + 4], vt[i + 5], vt[i + 6], vt[i + 7]);
        out << buf;
    }
    size_t i = 0;
    for (; i + 10 <= idx.size(); i += 10) {
        out << "IDX10";
        for (size_t j = 0; j < 10; ++j) out << " " << idx[i + j];
        out << "\n";
    }
    for (; i < idx.size(); ++i) out << "IDX " << idx[i] << "\n";
    out << "\n" << cmds.str();
    return out ? kept : 0;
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

    // The snow shell's files are named after the aircraft (its .acf's path,
    // size and date) and the shell options, so they are built once.
    shellKey_.clear();
    if (!shellOpt_.dir.empty() && path[0]) {
        std::error_code ec;
        const fs::path acfPath = fs::u8path(path);
        const auto size = fs::file_size(acfPath, ec);
        const long long when = static_cast<long long>(
            std::chrono::duration_cast<std::chrono::seconds>(fs::last_write_time(acfPath, ec).time_since_epoch()).count());
        std::ostringstream id;
        id << path << "|" << size << "|" << when << "|" << shellOpt_.thick << "|" << shellOpt_.minUp << "|"
           << shellOpt_.maxTris << "|" << shellOpt_.texture << "|" << kShellFormat;
        char hex[32];
        std::snprintf(hex, sizeof(hex), "%016llx",
                      static_cast<unsigned long long>(std::hash<std::string>()(id.str())));
        shellKey_ = hex;
    }
    if (!force && path == scannedPath_ && maxBeams == scannedMax_ && shellKey_ == scannedShellKey_) return beams_;
    scannedPath_ = path;
    scannedMax_ = maxBeams;
    scannedShellKey_ = shellKey_;
    beams_.clear();
    drips_.clear();
    wipers_.clear();
    shellParts_.clear();
    if (!path[0]) return beams_;
    xppLog("Reading the aircraft's lights from %s", path);

    // A shell built before: its list of parts.
    bool buildShell = !shellKey_.empty();
    const fs::path shellIndex = fs::u8path(shellOpt_.dir) / fs::u8path("shell_" + shellKey_ + ".txt");
    if (buildShell) {
        std::ifstream idx(shellIndex);
        std::string head;
        if (idx && std::getline(idx, head) && head.rfind("XPParticles shell", 0) == 0) {
            ShellPart sp;
            while (idx >> sp.file >> sp.offset.x >> sp.offset.y >> sp.offset.z >> sp.tris) shellParts_.push_back(sp);
            buildShell = false;
            xppLog("Snow on the aircraft: using the shell built before (shell_%s, %d part(s))", shellKey_.c_str(),
                   static_cast<int>(shellParts_.size()));
        }
    }
    std::vector<ShellObj> shellObjs;
    std::vector<std::string> shellNames;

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
    std::vector<WiperDef> allWipers;
    int lines = 0, objs = 0;
    const fs::path dir = acf.parent_path();
    // The 3D model too, for where water drips off (about 2 MB; once per aircraft).
    auto grid = std::make_unique<Grid>();
    const auto t0 = std::chrono::steady_clock::now();
    for (const auto& o : objFile) {
        if (o.second.empty()) continue;
        std::error_code ec;
        fs::path p = dir / "objects" / fs::u8path(o.second);
        if (!fs::exists(p, ec)) p = dir / fs::u8path(o.second);
        if (!fs::exists(p, ec)) continue;
        ++objs;
        xppLog("  reading %s", o.second.c_str());
        ShellObj* so = nullptr;
        if (buildShell) {
            shellObjs.emplace_back();
            so = &shellObjs.back();
            const Vec3& off = objOff[o.first];
            so->offset = {off.x - cg.x, off.y - cg.y, off.z - cg.z};
            shellNames.push_back(o.second);
        }
        readObj(p, objOff[o.first], cg, found, generic, lines, grid.get(), so, &allWipers);
    }

    // The fuselage's width and where its nose is (front of the centre strip).
    double hw = 0;
    if (grid->tris > 0) findDrips(*grid, hw);
    int k0 = -1, k1 = -1;
    {
        const int c0 = Grid::col(0.0);
        for (int k = 0; k < Grid::kNz; ++k)
            if (grid->has(c0, k) || grid->has(c0 - 1, k)) {
                if (k0 < 0) k0 = k;
                k1 = k;
            }
    }
    const double frontZ = k0 >= 0 ? Grid::kZ0 + k0 * Grid::kCz : -1e9;
    const double frontLen = k0 >= 0 ? (k1 - k0 + 1) * Grid::kCz : 0;

    // The windshield wipers: blades 0.3 to 3 m long sweeping at least 20
    // degrees, at the front of the fuselage (not switch knobs in the
    // cockpit); one per pivot (LODs repeat them); the longest few, left to right.
    {
        std::vector<WiperDef> ws;
        for (const WiperDef& w : allWipers) {
            const bool ok = w.tip >= 0.3 && w.tip <= 3 && w.aMax - w.aMin >= 20 && k0 >= 0 &&
                            w.pivot.z < frontZ + 0.3 * frontLen && std::fabs(w.pivot.x) < hw + 1;
            if (!ok) continue;
            bool dup = false;
            for (WiperDef& k : ws)
                if (k.ref == w.ref && lenv(subv(k.pivot, w.pivot)) < 0.3) {
                    if (w.tip > k.tip) k = w;
                    dup = true;
                }
            if (!dup) ws.push_back(w);
        }
        std::stable_sort(ws.begin(), ws.end(), [](const WiperDef& a, const WiperDef& b) { return a.tip > b.tip; });
        if (static_cast<int>(ws.size()) > kMaxWipers) ws.resize(kMaxWipers);
        std::stable_sort(ws.begin(), ws.end(), [](const WiperDef& a, const WiperDef& b) { return a.pivot.x < b.pivot.x; });
        wipers_ = ws;
        xppLog("Windshield wipers: %d found (%d wiper animation(s) in the model)", static_cast<int>(wipers_.size()),
               static_cast<int>(allWipers.size()));
        for (size_t i = 0; i < wipers_.size(); ++i) {
            const WiperDef& w = wipers_[i];
            xppLog("  wiper %d: pivot %.2f m right, %.2f m up, %.2f m ahead of the CG, axis %.2f %.2f %.2f, reach "
                   "%.2f..%.2f m, sweeps %.0f..%.0f deg (now %.0f), on %s",
                   static_cast<int>(i), w.pivot.x, w.pivot.y, -w.pivot.z, w.axis.x, w.axis.y, w.axis.z, w.inner, w.tip,
                   w.aMin, w.aMax, wiperAngle(w), w.ref.c_str());
        }
        if (wipers_.empty() && !allWipers.empty())
            for (const WiperDef& w : allWipers)
                xppLog("  (left out: %s at %.2f m ahead of the CG, reach %.2f m, sweep %.0f deg)", w.ref.c_str(),
                       -w.pivot.z, w.tip, w.aMax - w.aMin);
    }

    // The snow shell: the faces open to the sky, at most maxTris of them
    // (the biggest), one OBJ per object.
    if (buildShell) {
        try {
            std::vector<float> areas;
            for (const ShellObj& so : shellObjs)
                for (const ShellTri& t : so.tris)
                    if (shellKeeps(t, *grid, shellOpt_.minUp, 0)) areas.push_back(t.area);
            double minArea = 0;
            if (static_cast<long>(areas.size()) > shellOpt_.maxTris && shellOpt_.maxTris > 0) {
                std::nth_element(areas.begin(), areas.begin() + shellOpt_.maxTris, areas.end(), std::greater<float>());
                minArea = areas[static_cast<size_t>(shellOpt_.maxTris)];
            }
            long total = 0;
            std::ofstream idx(shellIndex, std::ios::trunc);
            idx << "XPParticles shell " << kShellFormat << "\n";
            for (size_t i = 0; i < shellObjs.size(); ++i) {
                ShellPart sp;
                sp.file = "shell_" + shellKey_ + "_" + std::to_string(i) + ".obj";
                sp.offset = shellObjs[i].offset;
                sp.tris = writeShellObj(shellObjs[i], *grid, shellOpt_, minArea, frontZ, frontLen, hw, wipers_,
                                        fs::u8path(shellOpt_.dir) / fs::u8path(sp.file));
                shellObjs[i].vt.clear();
                if (sp.tris <= 0) continue;
                total += sp.tris;
                idx << sp.file << " " << sp.offset.x << " " << sp.offset.y << " " << sp.offset.z << " " << sp.tris << "\n";
                shellParts_.push_back(sp);
                xppLog("  snow shell for %s: %ld faces", shellNames[i].c_str(), sp.tris);
            }
            if (!idx) {
                xppLog("Snow on the aircraft: could not write %s", shellIndex.u8string().c_str());
                shellParts_.clear();
            }
            xppLog("Snow on the aircraft: built a shell of %ld faces in %d part(s)%s", total,
                   static_cast<int>(shellParts_.size()),
                   minArea > 0 ? " (the smallest left out to stay under shell_max_tris)" : "");
        } catch (...) {
            xppLog("Snow on the aircraft: could not build the shell");
            shellParts_.clear();
        }
        shellObjs.clear();
    }

    // Where water drips off.
    {
        drips_ = grid->tris > 0 ? findDrips(*grid, hw) : std::vector<DripEdge>();
        groundY_ = grid->lowest < 1e8 ? grid->lowest : -2.0;
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        xppLog("Aircraft model: %ld triangles read in %.0f ms (with the lights); fuselage %.1f m wide, lowest point "
               "%.1f m below the CG; %d place(s) water can drip from",
               grid->tris, ms, 2 * hw, -groundY_, static_cast<int>(drips_.size()));
        if (grid->tris == 0) xppLog("  (no triangles found: the model may be encrypted; no dripping water)");
        for (size_t i = 0; i < drips_.size() && i < 40; ++i) {
            const DripEdge& d = drips_[i];
            xppLog("  drip %d: %s from %.1f m right, %.1f m up, %.1f m aft to %.1f m right, %.1f m up, %.1f m aft "
                   "of the CG, %.1f m2 draining to it",
                   static_cast<int>(i), d.belly ? "belly" : "edge", d.a.x, d.a.y, d.a.z, d.b.x, d.b.y, d.b.z, d.area);
        }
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

double AircraftLights::wiperAngle(const WiperDef& w)
{
    return wiperKeyed(w, objRef(w.ref));
}
