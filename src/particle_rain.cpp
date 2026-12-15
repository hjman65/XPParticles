#include "particle_rain.h"

#include "log.h"

#include "XPLMProcessing.h"
#include "XPLMUtilities.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

const int kMaxParticles = 16000; // per particle type; X-Plane allows at most 16384
const double kBeamCap = 5000;   // most drops in one light beam segment (frame rate; 3000 until v0.6.7)
const double kBeamMaxHalf = 15; // beam boxes at most 30 m each way (v0.4.8, with 114 m boxes, crashed X-Plane on load)
const int kMaxBeams = 10;
const int kSpaceWorld = 0, kSpaceAcfInterior = 1, kSpaceAcfExterior = 2; // XPLMCoordinateSpace_t (SDK 4.4)
const float kLightOn = 0.05f;   // a light's brightness ratio above this counts as on
const double kBeamTotal = 80000; // most drops in all beams together (40000 until v0.6.7; the v0.5.x crashes were the boxes' orientation, not the count)

// Datarefs of the main system, in registration order. Per layer (from kNear
// or kFar): side rate, below rate, above rate, hole w, y0, y1, then the
// hole's upwind plug: rate below y = 0, rate above it, where it starts in z.
enum { kSpeed, kAlpha, kHeading, kPitch, kNear, kFar = kNear + 9, kMainRefs = kFar + 9 };
const double kRadToDeg = 180.0 / 3.14159265358979323846;

// ------------------------------------------------------------------ PNG

uint32_t crc32(const unsigned char* data, size_t n, uint32_t crc = 0)
{
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void put32(std::vector<unsigned char>& v, uint32_t x)
{
    v.push_back(static_cast<unsigned char>(x >> 24));
    v.push_back(static_cast<unsigned char>(x >> 16));
    v.push_back(static_cast<unsigned char>(x >> 8));
    v.push_back(static_cast<unsigned char>(x));
}

void chunk(std::vector<unsigned char>& png, const char* type, const std::vector<unsigned char>& data)
{
    put32(png, static_cast<uint32_t>(data.size()));
    std::vector<unsigned char> td(type, type + 4);
    td.insert(td.end(), data.begin(), data.end());
    png.insert(png.end(), td.begin(), td.end());
    put32(png, crc32(td.data(), td.size()));
}

// Uncompressed RGBA PNG (zlib "stored" blocks), so no zlib is needed.
bool writePng(const std::string& path, int w, int h, const std::vector<unsigned char>& rgba)
{
    std::vector<unsigned char> raw;
    for (int y = 0; y < h; ++y) {
        raw.push_back(0); // filter: none
        raw.insert(raw.end(), rgba.begin() + y * w * 4, rgba.begin() + (y + 1) * w * 4);
    }
    std::vector<unsigned char> z = {0x78, 0x01};
    size_t pos = 0;
    do {
        const size_t n = std::min<size_t>(65535, raw.size() - pos);
        z.push_back(pos + n == raw.size() ? 1 : 0);
        z.push_back(static_cast<unsigned char>(n));
        z.push_back(static_cast<unsigned char>(n >> 8));
        z.push_back(static_cast<unsigned char>(~n));
        z.push_back(static_cast<unsigned char>(~n >> 8));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
    } while (pos < raw.size());
    uint32_t a = 1, b = 0;
    for (unsigned char c : raw) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    put32(z, (b << 16) | a);

    std::vector<unsigned char> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<unsigned char> ihdr;
    put32(ihdr, static_cast<uint32_t>(w));
    put32(ihdr, static_cast<uint32_t>(h));
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0}); // 8-bit RGBA
    chunk(png, "IHDR", ihdr);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", {});

    std::ofstream out(fs::u8path(path), std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return static_cast<bool>(out);
}

// A soft white streak along the texture's vertical axis.
bool writeStreakTexture(const std::string& path)
{
    const int w = 16, h = 64;
    std::vector<unsigned char> rgba(static_cast<size_t>(w * h * 4));
    for (int y = 0; y < h; ++y) {
        const double v = (y + 0.5) / h;
        const double ends = std::sin(3.14159265 * v); // fade at both ends
        for (int x = 0; x < w; ++x) {
            const double u = (x + 0.5 - w * 0.5) / (w * 0.22);
            const double a = std::exp(-u * u) * ends;
            unsigned char* p = &rgba[static_cast<size_t>((y * w + x) * 4)];
            p[0] = p[1] = p[2] = 255;
            p[3] = static_cast<unsigned char>(std::lround(std::min(1.0, a) * 255.0));
        }
    }
    return writePng(path, w, h, rgba);
}

// A round, soft dot for snowflakes (billboards, not streaks), fading to
// exactly 0 at the edges.
bool writeFlakeTexture(const std::string& path)
{
    const int n = 32;
    std::vector<unsigned char> rgba(static_cast<size_t>(n * n * 4));
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const double u = (x + 0.5) / n - 0.5, v = (y + 0.5) / n - 0.5;
            const double r = std::sqrt(u * u + v * v) / 0.5;
            const double a = r >= 1 ? 0.0 : std::exp(-3.0 * r * r) * std::cos(1.5707963 * r);
            unsigned char* p = &rgba[static_cast<size_t>((y * n + x) * 4)];
            p[0] = p[1] = p[2] = 255;
            p[3] = static_cast<unsigned char>(std::lround(std::min(1.0, a) * 255.0));
        }
    return writePng(path, n, n, rgba);
}

// How far (degrees) each particle's direction strays from its box's: 9 for
// rain (gusts), snow_flutter_deg for snow. Set by start() before writing.
double gSpreadDeg = 9;
// How much each particle's speed and life vary (+-, as a share): rain drops
// differ a lot; snowflakes less, so how far one can go is better known.
double gSpeedVar = 0.3, gLifeVar = 0.4;
// Each particle's size, as a share of the layer's: snowflakes vary more.
double gSizeLo = 0.4, gSizeHi = 1.6;

// ------------------------------------------------------------------ PSS

// A keyframe table that is constant over particle life.
std::string curve(const char* name, double v)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(6);
    s << name << "\nINTERP_MODE LINEAR\n\t0.000000\t" << v << "\n\t1.000000\t" << v << "\nEND_KEYFRAME_TABLE\n";
    return s.str();
}

// An emitter table with a random range, constant or driven by a dataref slot.
std::string range(const char* name, double lo, double hi, int slot = 0, double x1 = 1.0, double lo1 = -1,
                  double hi1 = -1)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(6);
    s << name << "\n";
    if (slot > 0) s << "SLOT " << slot << "\n";
    s << "INTERP_MODE LINEAR\n\t0.000000\t" << lo << "\t" << hi << "\n\t" << x1 << "\t" << (lo1 < 0 ? lo : lo1)
      << "\t" << (hi1 < 0 ? hi : hi1) << "\nEND_KEYFRAME_TABLE\n";
    return s.str();
}

} // namespace

// ------------------------------------------------------------- datarefs

namespace {

float getValue(void* ref) { return *static_cast<const float*>(ref); }

void registerSystem(ParticleRain::System& s, const std::string& prefix, const std::vector<std::string>& names)
{
    s.refNames.clear();
    s.values.assign(names.size(), 0.0f); // sized once: the accessors point into it
    s.refs.assign(names.size(), nullptr);
    size_t i = 0;
    for (const std::string& n : names) {
        s.refNames.push_back(prefix + n);
        s.refs[i] = XPLMRegisterDataAccessor(s.refNames[i].c_str(), xplmType_Float, 0, nullptr, nullptr, getValue,
                                             nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                             nullptr, &s.values[i], nullptr);
        ++i;
    }
}

void unregisterSystem(ParticleRain::System& s)
{
    for (XPLMDataRef& r : s.refs) {
        if (r) XPLMUnregisterDataAccessor(r);
        r = nullptr;
    }
}

} // namespace

void ParticleRain::registerDatarefs()
{
    auto reg = [](System& s, const std::string& prefix) {
        registerSystem(s, prefix,
                   {"speed", "alpha", "heading", "pitch", "near_side_rate", "near_below_rate", "near_above_rate",
                    "near_w", "near_y0", "near_y1", "near_plug_lo_rate", "near_plug_hi_rate", "near_plug_z",
                    "far_side_rate", "far_below_rate", "far_above_rate", "far_w", "far_y0", "far_y1",
                    "far_plug_lo_rate", "far_plug_hi_rate", "far_plug_z"});
    };
    for (int i = 0; i < kMainSystems; ++i)
        reg(main_[i], i == 0 ? std::string("xpparticles/pss/") : "xpparticles/pss" + std::to_string(i + 1) + "/");
    for (int i = 0; i < kDistantSystems; ++i) reg(distant_[i], "xpparticles/distant" + std::to_string(i + 1) + "/");
    for (int i = 0; i < kMaxSegments; ++i)
        registerSystem(beams_[i], "xpparticles/beam/" + std::to_string(i) + "/",
                       {"speed", "alpha", "heading", "pitch", "side_rate", "below_rate", "above_rate", "w", "y0", "y1"});
    {
        // The windshield cells after these two (see updateShell).
        std::vector<std::string> names = {"coverage", "inside"};
        for (int i = 0; i < kWsCells; ++i) names.push_back("ws" + std::to_string(i));
        registerSystem(shellRefs_, "xpparticles/shell/", names);
    }
    registerSystem(drift_, "xpparticles/drift/",
                   {"speed", "alpha", "heading", "pitch", "side_rate", "below_rate", "above_rate", "w", "y0", "y1"});
    for (int i = 0; i < kMaxDrips; ++i)
        registerSystem(drips_[i], "xpparticles/drip/" + std::to_string(i) + "/",
                       {"speed", "alpha", "heading", "pitch", "side_rate", "below_rate", "above_rate", "w", "y0", "y1"});
}

void ParticleRain::unregisterDatarefs()
{
    for (System& s : main_) unregisterSystem(s);
    for (System& s : distant_) unregisterSystem(s);
    for (System& s : beams_) unregisterSystem(s);
    for (System& s : drips_) unregisterSystem(s);
    unregisterSystem(drift_);
    unloadShell();
    unregisterSystem(shellRefs_);
    if (probe_) XPLMDestroyProbe(probe_);
    probe_ = nullptr;
}

// ------------------------------------------------------------- files

// The .pss keyword for "axial billboard" streaks isn't documented, so look
// for it in the particle files X-Plane ships.
std::string ParticleRain::billboardMode()
{
    if (billboardSearched_) return billboard_;
    billboardSearched_ = true;

    char sys[2048] = {0};
    XPLMGetSystemPath(sys);
    const fs::path root = fs::u8path(sys);
    std::set<std::string> modes;
    const fs::path dirs[] = {root / "Resources", root / "Aircraft" / "Laminar Research"};
    for (const fs::path& dir : dirs) {
        std::error_code ec;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            std::string ext = it->path().extension().u8string();
            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (ext != ".pss") continue;
            std::ifstream in(it->path());
            std::string line;
            while (std::getline(in, line)) {
                std::istringstream ls(line);
                std::string key, val;
                if (ls >> key >> val && key == "BILLBOARD_MODE") modes.insert(val);
            }
        }
    }
    std::string all;
    for (const std::string& m : modes) all += (all.empty() ? "" : ", ") + m;
    xppLog("Particle billboard modes used by X-Plane's own particle files: %s", all.empty() ? "none" : all.c_str());

    billboard_ = "BILLBOARD";
    for (const std::string& m : modes)
        if (m.find("AXIAL") != std::string::npos) billboard_ = m;
    if (billboard_ == "BILLBOARD")
        xppLog("No axial billboard mode found; rain particles will be camera-facing sprites, not streaks");
    else
        xppLog("Rain particles use BILLBOARD_MODE %s", billboard_.c_str());
    return billboard_;
}

namespace {

// One kind of rain particle (a .pss PARTICLE block).
struct Layer {
    const char* name;
    int maxParticles;
    double width, length, alpha;
    double lit;      // how much sun/sky light brightens it (ambient and diffuse)
    double emissive; // how much it glows by itself
    float tint[3];
    bool additive;   // ADD: only adds light (clear drops glinting); else BLEND (covers what's behind)
    bool fadeIn = true; // false: full opacity from birth (drops entering a light beam)
};

std::string particleBlock(const Layer& L, const std::string& mode)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(6);
    s << "PARTICLE\n NAME " << L.name << "\n MAX_PARTICLES " << L.maxParticles << "\n BILLBOARD_MODE " << mode
      << "\n BLEND_MODE " << (L.additive ? "ADD" : "BLEND")
      << "\n TEX_CELLS_X 1\n TEX_CELLS_Y 1\n ANIM_CELL_START 0\n ANIM_CELL_COUNT 1\n"
         " ANIM_CELL_REPEAT 1\n ANIM_CELL_RANDOM 0\n";
    s << curve("ANIM_CELL_KF", 0);
    s << curve("SIZE_CURVE", L.width);
    // Fade in and out over the particle's life so particles don't pop.
    s << "ALPHA_CURVE\nINTERP_MODE LINEAR\n\t0.000000\t" << (L.fadeIn ? 0.0 : L.alpha) << "\n\t0.150000\t"
      << L.alpha << "\n\t0.750000\t"
      << L.alpha << "\n\t1.000000\t0.000000\nEND_KEYFRAME_TABLE\n";
    s << curve("LENGTH_CURVE", L.length);
    s << " DIFFUSE " << L.lit << "\n AMBIENT " << L.lit << "\n";
    s << curve("EMISSIVE", L.emissive);
    s << "TINT\nINTERP_MODE LINEAR\n\t0.000000\t" << L.tint[0] << "\t" << L.tint[1] << "\t" << L.tint[2]
      << "\n\t1.000000\t" << L.tint[0] << "\t" << L.tint[1] << "\t" << L.tint[2] << "\nEND_KEYFRAME_TABLE\n";
    s << curve("GRAVITY_CURVE", 0) << curve("TURBULENCE", 0) << curve("DRAG_CURVE", 0) << curve("SPIN_CURVE", 0);
    s << curve("ELASTICITY", 1);
    s << " COLLISION_MODE " << "NONE\nEND_PARTICLE\n";
    return s.str();
}

// An emitter table with a random range lo..hi that moves linearly from
// (lo0, hi0) at dataref value x0 to (lo1, hi1) at x1 (slot = the dataref).
std::string keyed(const char* name, int slot, double x0, double lo0, double hi0, double x1, double lo1, double hi1)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(6);
    s << name << "\nSLOT " << slot << "\nINTERP_MODE LINEAR\n\t" << x0 << "\t" << lo0 << "\t" << hi0 << "\n\t" << x1
      << "\t" << lo1 << "\t" << hi1 << "\nEND_KEYFRAME_TABLE\n";
    return s.str();
}

// One emitter (with a single sub-emitter: several in one emitter crashed
// X-Plane 12.4) spawning in the box dx * dy * dz, which are keyframe tables.
// drefs are the datarefs for slots 1.. in order: 1 = rate (particles/s),
// 2 = speed (m/s), 3 = opacity multiplier, then whatever dx/dy/dz and, if
// aimed, the emission heading (slot 6) and pitch (slot 7) use. Adds the
// EMITTER line for the OBJ to objLines.
std::string emitter(const std::string& name, int type, double life, const std::string& dx, const std::string& dy,
                    const std::string& dz, bool aimed, const std::vector<std::string>& drefs, std::string& objLines)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(6);
    objLines += "EMITTER " + name + " 0 0 0 0 0 0\n";
    s << "EMITTER\n NAME " << name << "\n EMIT_MODE STREAM\n";
    s << "SUB_EMITTER\n PARTICLE_TYPE " << type << "\n";
    s << keyed("EMIT_RATE", 1, 0, 0, 0, 200000, 200000, 200000);
    // Drops of different sizes fall at different speeds: up to 30% slower or faster.
    s << keyed("INITIAL_SPEED", 2, 0, 0, 0, 200, 200 * (1 - gSpeedVar), 200 * (1 + gSpeedVar));
    s << range("ROTATION_SPEED", 1, 1);
    // Slightly different angles, so streaks aren't all parallel. Aimed:
    // heading + 180 and pitch + 90 (degrees, in the object) from datarefs.
    // Gusts tilt each drop a little differently: up to gSpreadDeg (9 for
    // rain; more for fluttering snow).
    const double sp = gSpreadDeg;
    if (aimed)
        s << keyed("INITIAL_HEADING", 6, 0, -180 - sp, -180 + sp, 360, 180 - sp, 180 + sp)
          << keyed("INITIAL_PITCH", 7, 0, -90 - sp, -90 + sp, 180, 90 - sp, 90 + sp);
    else
        s << range("INITIAL_HEADING", -sp, sp) << range("INITIAL_PITCH", -sp, sp);
    s << "DX\n" << dx << "DY\n" << dy << "DZ\n" << dz;
    s << range("DLON", 0, 0) << range("DLAT", 0, 0) << range("INITIAL_ROTATION", 0, 0);
    s << range("INITIAL_SIZE", gSizeLo, gSizeHi);
    s << keyed("INITIAL_ALPHA", 3, 0, 0, 0, 1, 0.35, 1.0);
    s << range("TIME_TO_LIVE", life * (1 - gLifeVar), life * (1 + gLifeVar));
    s << "END_SUB_EMITTER\n";
    s << "DATAREFS " << drefs.size() + 1 << "\nDREF \n";
    for (const std::string& d : drefs) s << "DREF " << d << "\n";
    s << "END_EMITTER\n";
    return s.str();
}

// Keyframe table bodies (after the DX/DY/DZ keyword) for emitter boxes.
std::string fixedRange(double lo, double hi)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(6);
    s << "INTERP_MODE LINEAR\n\t0.000000\t" << lo << "\t" << hi << "\n\t1.000000\t" << lo << "\t" << hi
      << "\nEND_KEYFRAME_TABLE\n";
    return s.str();
}
std::string slotRange(int slot, double lo0, double hi0, double lo1, double hi1)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(6);
    s << "SLOT " << slot << "\nINTERP_MODE LINEAR\n\t0.000000\t" << lo0 << "\t" << hi0 << "\n\t1.000000\t" << lo1
      << "\t" << hi1 << "\nEND_KEYFRAME_TABLE\n";
    return s.str();
}

// One layer of the main rain: a box of half-size b around the instance that
// leaves out a hole running right through it along z, the way the rain moves
// past the camera (the object's -z). The hole is |x| < w, y0 < y < y1, set
// every frame through datarefs (as 0..1 of the box), so nothing starts where
// it would pass the camera or, from inside the aircraft, its fuselage.
// Four emitters: left and right of the hole, and below and above it.
// refs: side rate, below rate, above rate, w, y0, y1, then speed, alpha,
// heading, pitch.
// bx, by, bz: the box's half-sizes (a cube for the main rain; long and
// narrow along a light beam). The hole fractions keep meaning 0..1 of each.
std::string layerEmitters(const std::string& prefix, int type, double bx, double by, double bz, double life,
                          const std::vector<std::string>& r, std::string& objLines)
{
    const std::string fullY = fixedRange(-by, by), fullZ = fixedRange(-bz, bz);
    const std::string& speed = r[6];
    const std::string& alpha = r[7];
    std::string s;
    // Slot 4: w; slot 5: y0 or y1.
    s += emitter(prefix + "_left", type, life, slotRange(4, -bx, 0, -bx, -bx), fullY, fullZ, true,
                 {r[0], speed, alpha, r[3], r[3], r[8], r[9]}, objLines);
    s += emitter(prefix + "_right", type, life, slotRange(4, 0, bx, bx, bx), fullY, fullZ, true,
                 {r[0], speed, alpha, r[3], r[3], r[8], r[9]}, objLines);
    s += emitter(prefix + "_below", type, life, slotRange(4, 0, 0, -bx, bx), slotRange(5, -by, -by, -by, by), fullZ,
                 true, {r[1], speed, alpha, r[3], r[4], r[8], r[9]}, objLines);
    s += emitter(prefix + "_above", type, life, slotRange(4, 0, 0, -bx, bx), slotRange(5, -by, by, by, by), fullZ,
                 true, {r[2], speed, alpha, r[3], r[5], r[8], r[9]}, objLines);
    // The main layers also fill the hole where it is far enough upwind that
    // nothing starting there lives to reach the camera or the fuselage
    // (z > slot 8): in two parts, below and above y = 0 (slot 5: y0, y1).
    if (r.size() >= 13) {
        const std::string plugZ = slotRange(8, -bz, bz, bz, bz);
        s += emitter(prefix + "_plug_lo", type, life, slotRange(4, 0, 0, -bx, bx), slotRange(5, -by, 0, by, 0), plugZ,
                     true, {r[10], speed, alpha, r[3], r[4], r[8], r[9], r[12]}, objLines);
        s += emitter(prefix + "_plug_hi", type, life, slotRange(4, 0, 0, -bx, bx), slotRange(5, 0, -by, 0, by), plugZ,
                     true, {r[11], speed, alpha, r[3], r[5], r[8], r[9], r[12]}, objLines);
    }
    return s;
}

int maxFor(double count) { return std::min(kMaxParticles, std::max(50, static_cast<int>(count * 1.25))); }

std::string pssHeader(const std::string& tex) { return "A\n1000\nPARTICLE_SYSTEM\n\n TEXTURE " + tex + "\n"; }
const char* kPssFooter = " TEX_CELLS_X 1\n TEX_CELLS_Y 1\nDATAREFS 0\nEND_PARTICLE_SYSTEM\n";

double clampd(double v, double lo, double hi) { return std::min(std::max(v, lo), hi); }

} // namespace

// How many systems the main rain or snow needs for its most particles.
int ParticleRain::mainSystemsFor(const Params& p)
{
    const double most = std::max(p.particle_count, p.particle_far_count);
    return static_cast<int>(clampd(std::ceil(most / kMaxParticles), 1, kMainSystems));
}

// The distant snow as settings for a main system: its near layer is the
// middle distance, its far layer the far distance. The flakes are drawn big
// to show at all out there, so they keep away from the camera in proportion
// (the far layer twice as far as the middle one).
Params ParticleRain::distantParams(const Params& in)
{
    Params p = in;
    p.particle_count = std::min(std::max(in.snow_mid_count, 0.0f), static_cast<float>(kDistantSystems * kMaxParticles));
    p.particle_far_count = std::min(std::max(in.snow_distant_count, 0.0f), static_cast<float>(kDistantSystems * kMaxParticles));
    p.particle_box_m = std::max(in.snow_mid_box_m, 20.0f);
    p.particle_far_box_m = std::max(in.snow_distant_box_m, p.particle_box_m * 1.5f);
    p.particle_width_m = p.particle_length = in.snow_mid_width_m;
    p.particle_far_width_m = p.particle_far_length = in.snow_distant_width_m;
    p.particle_alpha = p.particle_far_alpha = in.snow_distant_alpha;
    p.particle_core_m = std::min(0.22f * p.particle_box_m, 220.0f * in.snow_mid_width_m);
    return p;
}

std::string ParticleRain::mainSystem(const std::string& tex, const Params& p, const System& sys, int share,
                                     std::string& objLines)
{
    // Snow: round dots facing you, not streaks along the motion.
    const std::string mode = snow_ ? std::string("BILLBOARD") : billboardMode();
    const double life = std::max(p.particle_life_s, 0.1f);
    const double nearBox = std::max(p.particle_box_m, 1.0f);
    const double farBox = std::max(p.particle_far_box_m, static_cast<float>(nearBox) * 1.5f);
    const double nearCount = std::max(p.particle_count, 0.0f) / share,
                 farCount = std::max(p.particle_far_count, 0.0f) / share;
    const double lit = clampd(p.particle_lit, 0, 1);
    // Rain is clear: greyish, and by default added as light rather than painted over the scene.
    const float tint = static_cast<float>(clampd(p.particle_tint, 0, 1));
    const bool additive = p.particle_additive != 0;

    const Layer nearL = {"rain_near", maxFor(nearCount), p.particle_width_m, p.particle_length, p.particle_alpha,
                         lit, p.particle_emissive, {0.9f * tint, 0.95f * tint, tint}, additive};
    const Layer farL = {"rain_far", maxFor(farCount), p.particle_far_width_m, p.particle_far_length,
                        p.particle_far_alpha, lit, p.particle_emissive, {0.9f * tint, 0.95f * tint, tint}, additive};

    std::string s = pssHeader(tex) + particleBlock(nearL, mode) + particleBlock(farL, mode);
    // Dataref order per layer for layerEmitters; see registerDatarefs.
    const std::vector<std::string>& n = sys.refNames;
    auto refsFor = [&](int base) {
        return std::vector<std::string>{n[base],     n[base + 1], n[base + 2], n[base + 3], n[base + 4],
                                        n[base + 5], n[kSpeed],   n[kAlpha],   n[kHeading], n[kPitch],
                                        n[base + 6], n[base + 7], n[base + 8]};
    };
    s += layerEmitters("rain_near", 0, nearBox, nearBox, nearBox, life, refsFor(kNear), objLines);
    s += layerEmitters("rain_far", 1, farBox, farBox, farBox, life, refsFor(kFar), objLines);
    return s + kPssFooter;
}

// The density the beam particles match: the near layer's close to the
// aircraft. For snow, further out the far layer's: it is much sparser (its
// flakes are bigger), and matching the near layer all along the beam put
// many more flakes in the lights than outside them (v0.8.2). Rain keeps the
// near layer's: its drops are only seen in the lights.
double ParticleRain::densityAt(const Segment& sg) const
{
    if (!snow_) return mainDensity_;
    const double t = clampd((sg.d - nearBox_) / nearBox_, 0, 1);
    return mainDensity_ + (std::min(farDensity_, mainDensity_) - mainDensity_) * t;
}

// A beam box's half-size along the beam (axis 0) or across it (axis 1):
// long and narrow, or with beam_shape = 0 a cube.
double ParticleRain::segHalf(const Segment& sg, const Params& p, int axis)
{
    if (p.beam_shape == 0) return std::max(sg.h, std::max(sg.r, sg.vz));
    return axis == 0 ? sg.h : axis == 1 ? sg.r : sg.vz;
}

double ParticleRain::segVolume(const Segment& sg, const Params& p)
{
    return 8.0 * segHalf(sg, p, 0) * segHalf(sg, p, 1) * segHalf(sg, p, 2);
}

std::string ParticleRain::beamSystem(const std::string& tex, const Params& p, const Segment& seg,
                                     std::string& objLines)
{
    const bool additive = p.particle_additive != 0;
    const std::string mode = snow_ ? std::string("BILLBOARD") : billboardMode();
    const double life = std::max(p.beam_life_s, 0.1f);
    const double vol = segVolume(seg, p);
    const double count = densityAt(seg) * vol * std::max(p.beam_density, 0.0f) * seg.thin;
    // Lit only by the aircraft light: no sky light, glows by itself, light-coloured.
    // Full opacity from birth: when the light comes on, the beam fills at once.
    // Optionally a minimum apparent size far down a beam (beam_snow_far_mrad;
    // 0 = off: drawn bigger, far flakes looked huge, v0.8.4). Instead they
    // keep their true size and fade with distance (beam_snow_fade_m).
    const double width = snow_ ? std::max(static_cast<double>(p.beam_snow_size_m),
                                          seg.d * std::max(p.beam_snow_far_mrad, 0.0f) * 0.001)
                               : p.particle_width_m;
    // Full strength from birth: when the light comes on the beam is full at
    // once, like a switch (snowflakes faded in in v0.8.4-0.8.5); they still
    // fade out at the end of their life.
    const Layer L = {"beam", maxFor(count), width, snow_ ? width : p.beam_streak_length, p.beam_alpha, 0.0, 1.0,
                     {p.light_color_r, p.light_color_g, p.light_color_b}, additive, false};
    // The main rain's emitter layout (one emitter alone crashed X-Plane 12.4.4
    // as soon as it ran, v0.5.0/0.5.1), with no hole: the left and right
    // halves emit, below and above stay empty.
    const std::vector<std::string>& n = beams_[&seg - segments_.data()].refNames;
    const std::vector<std::string> refs = {n[kNear],     n[kNear + 1], n[kNear + 2], n[kNear + 3], n[kNear + 4],
                                           n[kNear + 5], n[kSpeed],    n[kAlpha],    n[kHeading],  n[kPitch]};
    return pssHeader(tex) + particleBlock(L, mode) +
           layerEmitters("beam", 0, segHalf(seg, p, 0), segHalf(seg, p, 1), segHalf(seg, p, 2), life, refs, objLines) +
           kPssFooter;
}

namespace {
const double kDripThick = 0.08; // a drip box's half-size across the edge and along the drops' path (m)
double dripHalfLength(const DripEdge& e)
{
    const double dx = e.b.x - e.a.x, dy = e.b.y - e.a.y, dz = e.b.z - e.a.z;
    return std::max(0.5 * std::sqrt(dx * dx + dy * dy + dz * dz), 0.25);
}
} // namespace

// Water dripping off one edge: a thin box along it, emitting drops that fall
// from the edge to the ground. Lit like the rain.
std::string ParticleRain::dripSystem(const std::string& tex, const Params& p, size_t i, std::string& objLines)
{
    const DripEdge& e = dripEdges_[i];
    const double life = dripLife_[i];
    const double count = std::max(p.drip_rate, 0.0f) * e.area * life;
    const float tint = static_cast<float>(clampd(p.particle_tint, 0, 1));
    // Full opacity from birth: a drop leaving the edge is there at once.
    const Layer L = {"drip", maxFor(count), p.drip_width_m, p.drip_length, p.drip_alpha, clampd(p.particle_lit, 0, 1),
                     p.particle_emissive, {0.9f * tint, 0.95f * tint, tint}, p.particle_additive != 0, false};
    const std::vector<std::string>& n = drips_[i].refNames;
    const std::vector<std::string> refs = {n[kNear],     n[kNear + 1], n[kNear + 2], n[kNear + 3], n[kNear + 4],
                                           n[kNear + 5], n[kSpeed],    n[kAlpha],    n[kHeading],  n[kPitch]};
    // Drips fall nearly straight and reach the ground: little spread, and
    // lives that vary less than rain's (restored after).
    const double spread = gSpreadDeg, lifeVar = gLifeVar;
    gSpreadDeg = 2;
    gLifeVar = 0.15;
    const std::string s = pssHeader(tex) + particleBlock(L, billboardMode()) +
                          layerEmitters("drip", 0, dripHalfLength(e), kDripThick, kDripThick, life, refs, objLines) +
                          kPssFooter;
    gSpreadDeg = spread;
    gLifeVar = lifeVar;
    return s;
}

// Drifting snow: a flat layer over the ground around the camera, as high as
// the "below" emitter is filled (set every frame by the wind), lit like snow.
// The layer's z runs along the snow's motion, like every rain box.
std::string ParticleRain::driftSystem(const std::string& tex, const Params& p, std::string& objLines)
{
    const double box = std::max(p.drift_box_m, 5.0f);
    const double half = 0.5 * std::max(p.drift_height_m, 0.2f);
    const double life = std::max(p.drift_life_s, 0.2f);
    const Layer L = {"drift", maxFor(std::max(p.drift_count, 0.0f)), p.drift_width_m, p.drift_length, p.drift_alpha,
                     clampd(p.snow_lit, 0, 1), p.snow_emissive, {1.0f, 1.0f, 1.0f}, p.snow_additive != 0};
    const std::vector<std::string>& n = drift_.refNames;
    const std::vector<std::string> refs = {n[kNear],     n[kNear + 1], n[kNear + 2], n[kNear + 3], n[kNear + 4],
                                           n[kNear + 5], n[kSpeed],    n[kAlpha],    n[kHeading],  n[kPitch]};
    // Snow skims the surface in nearly straight streams: little spread.
    const double spread = gSpreadDeg, lifeVar = gLifeVar;
    gSpreadDeg = 4;
    gLifeVar = 0.3;
    const std::string s = pssHeader(tex) + particleBlock(L, billboardMode()) +
                          layerEmitters("drift", 0, box, half, box, life, refs, objLines) + kPssFooter;
    gSpreadDeg = spread;
    gLifeVar = lifeVar;
    return s;
}

// ------------------------------------------------------------- lifetime

bool ParticleRain::load(System& s, const std::string& dir, const std::string& base, const std::string& pss,
                        const std::string& objLines)
{
    std::ofstream ps(fs::u8path(dir + base + ".pss"), std::ios::trunc);
    std::ofstream os(fs::u8path(dir + base + ".obj"), std::ios::trunc);
    ps << pss;
    os << "I\n800\nOBJ\n\nTEXTURE \nPARTICLE_SYSTEM " << base << ".pss\nPOINT_COUNTS 0 0 0 0\n\n" << objLines;
    ps.close();
    os.close();
    if (!ps || !os) {
        xppLog("Could not write %s%s.obj/.pss", dir.c_str(), base.c_str());
        return false;
    }

    // XPLMLoadObject wants a path relative to the X-Plane folder.
    char sys[2048] = {0};
    XPLMGetSystemPath(sys);
    std::string rel = dir + base + ".obj";
    const std::string root = sys;
    if (rel.compare(0, root.size(), root) == 0) rel = rel.substr(root.size());
    // Logged first, so if X-Plane crashes loading it, Log.txt says which one.
    xppLog("Loading %s", rel.c_str());
    s.obj = XPLMLoadObject(rel.c_str());
    if (!s.obj) {
        xppLog("X-Plane could not load %s; see the lines above from X-Plane for why", rel.c_str());
        return false;
    }
    show(s, true);
    if (!s.inst) xppLog("X-Plane could not create an instance of %s", rel.c_str());
    return s.inst != nullptr;
}

// Creates or destroys a loaded system's instance; destroying it takes its
// drops away at once.
void ParticleRain::show(System& s, bool on)
{
    if (on && !s.inst && s.obj) {
        std::vector<const char*> refs;
        for (const std::string& n : s.refNames) refs.push_back(n.c_str());
        refs.push_back(nullptr);
        s.inst = XPLMCreateInstance(s.obj, refs.data());
        s.space = kSpaceWorld; // place() moves it to the aircraft if wanted
    } else if (!on && s.inst) {
        XPLMDestroyInstance(s.inst);
        s.inst = nullptr;
    }
}

void ParticleRain::unload(System& s)
{
    if (s.inst) XPLMDestroyInstance(s.inst);
    if (s.obj) XPLMUnloadObject(s.obj);
    s.inst = nullptr;
    s.obj = nullptr;
    s.space = kSpaceWorld;
    for (float& v : s.values) v = 0;
}

// The settings for the current kind of precipitation: in snow, the rain's
// settings are replaced by the snow_* ones, so the rest of the code needs
// no special cases. Snow is fully separate from rain in the ini.
Params ParticleRain::effective(const Params& in) const
{
    Params p = in;
    if (!snow_) return p;
    p.particle_count = in.snow_count;
    p.particle_far_count = in.snow_far_count;
    p.rain_density_curve = in.snow_density_curve;
    p.particle_width_m = in.snow_width_m;
    p.particle_length = in.snow_width_m; // billboards: as tall as wide
    p.particle_alpha = in.snow_alpha;
    p.particle_far_width_m = in.snow_far_width_m;
    p.particle_far_length = in.snow_far_width_m;
    p.particle_far_alpha = in.snow_far_alpha;
    p.particle_life_s = in.snow_life_s;
    p.particle_lit = in.snow_lit;
    p.particle_tint = 1.0f; // white
    p.particle_additive = in.snow_additive;
    p.particle_emissive = in.snow_emissive;
    p.particle_night_visibility = in.snow_night_visibility;
    p.beam_alpha = in.beam_snow_alpha;
    p.beam_density = in.beam_snow_density;
    p.beam_life_s = in.beam_snow_life_s;
    p.beam_speed_scale = 1.0f; // flakes fall as slowly in the lights as outside
    return p;
}

void ParticleRain::start(const std::string& pluginDir, const Params& pIn, bool retry)
{
    stop(true); // the snow on the aircraft stays (reloading its big OBJs would stall the sim)
    // Rain or snow, from what the weather was last frame (at the very first
    // start, force_snow, or rain; update() asks for a restart if it changes).
    snow_ = lastSnowMix_ >= 0 ? lastSnowMix_ > 0.5f : pIn.force_snow > 0.5f;
    restartWanted_ = false;
    modeFrames_ = 0;
    gSpreadDeg = snow_ ? clampd(pIn.snow_flutter_deg, 0, 80) : 9.0;
    gSpeedVar = snow_ ? 0.1 : 0.3;
    gLifeVar = snow_ ? 0.2 : 0.4;
    gSizeLo = snow_ ? std::min(clampd(pIn.snow_size_min, 0.05, 1), 1.0) : 0.4;
    gSizeHi = snow_ ? clampd(pIn.snow_size_max, gSizeLo, 3) : 1.6;
    const Params p = effective(pIn);
    xppLog("Precipitation particles: %s", snow_ ? "snow (dots, snow_* settings)" : "rain (streaks)");
    if (p.particle_rain == 0) {
        xppLog("Particle rain is off (particle_rain = 0)");
        return;
    }

    const char sep = pluginDir.find('\\') != std::string::npos ? '\\' : '/';
    const std::string dir = pluginDir + sep + "particles" + sep;
    std::error_code ec;
    fs::create_directories(fs::u8path(dir), ec);

    // Snow on the aircraft: its shell is built (once per aircraft) while the
    // aircraft's files are read, before the first read below.
    {
        ShellOptions so;
        if (pIn.snow_shell != 0) {
            so.dir = dir;
            so.texture = "xpp_snow.png";
            so.thick = clampd(pIn.shell_thickness_m, 0.002, 0.3);
            so.minUp = clampd(pIn.shell_min_up, 0.1, 0.99);
            so.maxTris = static_cast<long>(clampd(pIn.shell_max_tris, 1000, 3000000));
        }
        acfLights_.setShell(so);
    }

    // Crash guard: this marker exists only while X-Plane loads and first runs
    // our particle files. If it is still there at start, that crashed the sim,
    // so don't try again unless the user asks.
    const fs::path marker = fs::u8path(dir + "loading.marker");
    // A marker left by another version is from a crash that version had
    // (v0.8.6 loaded at X-Plane startup, before the aircraft, and crashed).
    bool ours = false;
    if (fs::exists(marker, ec)) {
        std::ifstream in(marker);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        ours = text.find("v" XPP_VERSION " ") != std::string::npos;
        if (!ours) {
            in.close();
            fs::remove(marker, ec);
            xppLog("Ignoring a crash marker left by another version");
        }
    }
    blocked_ = ours && !retry;
    if (blocked_) {
        xppLog("Particle rain NOT loaded: loading it crashed X-Plane last time. Change the particle settings, "
               "then use Plugins > XPParticles > Reload settings to try again");
        return;
    }
    // Old generated files. X-Plane caches files by path, so every start uses
    // new names.
    for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().u8string().rfind("rain_", 0) == 0) fs::remove(it->path(), ec);
    }
    static unsigned counter = 0;
    const std::string gen =
        "rain_" + std::to_string(static_cast<unsigned long>(std::time(nullptr)) % 100000) + "_" + std::to_string(++counter);
    const std::string tex = gen + ".png";
    if (!(snow_ ? writeFlakeTexture(dir + tex) : writeStreakTexture(dir + tex))) {
        xppLog("Could not write the particle texture to %s", dir.c_str());
        return;
    }

    // Near-layer density, which the beam rain matches.
    const double nearBox = std::max(p.particle_box_m, 1.0f);
    // The beams keep their own number of drops (a budget of their own), as
    // tuned with these counts: heavy rain now has more around you.
    mainDensity_ = clampd(p.particle_count, 0, snow_ ? 12000 : 16000) / std::pow(2 * nearBox, 3.0);
    mainUsed_ = mainSystemsFor(p);
    distantUsed_ = 0;
    if (snow_) {
        const Params d = distantParams(p);
        const double most = std::max(d.particle_count, d.particle_far_count);
        distantUsed_ = static_cast<int>(clampd(std::ceil(most / kMaxParticles), 0, kDistantSystems));
    }
    nearBox_ = nearBox;
    {
        const double farBox = std::max(p.particle_far_box_m, static_cast<float>(nearBox) * 1.5f);
        farDensity_ = clampd(p.particle_far_count, 0, snow_ ? 10000 : 16000) / std::pow(2 * farBox, 3.0);
    }
    lastInside_ = -1;

    // From here until the rain has run a while, a crash is ours (see above).
    { std::ofstream(marker) << "XPParticles v" XPP_VERSION " was loading " << dir << gen << "\n"; }

    // The beams: the aircraft's own landing and taxi lights if it has any
    // X-Plane describes, or else the light_* settings.
    beamDefs_.clear();
    fallback_ = false;
    bool lightsScanned = false; // the aircraft's files were read (lights and, for drips, its 3D model)
    if (p.beam_rain != 0) {
        const int maxBeams = kMaxBeams;
        if (p.beam_from_aircraft != 0) {
            // An exception must never reach X-Plane: that crashes it.
            try {
                lightsScanned = true;
                beamDefs_ = acfLights_.scan(maxBeams, retry);
            } catch (const std::exception& e) {
                xppLog("Could not read the aircraft's lights (%s)", e.what());
                beamDefs_.clear();
            } catch (...) {
                xppLog("Could not read the aircraft's lights");
                beamDefs_.clear();
            }
        }
        if (beamDefs_.empty()) {
            fallback_ = true;
            const float x[] = {p.landing_l_x, p.landing_r_x, p.taxi_x}, y[] = {p.landing_l_y, p.landing_r_y, p.taxi_y},
                        z[] = {p.landing_l_z, p.landing_r_z, p.taxi_z},
                        pd[] = {p.landing_l_pitch_down, p.landing_r_pitch_down, p.taxi_pitch_down},
                        yw[] = {p.landing_l_yaw, p.landing_r_yaw, p.taxi_yaw},
                        outer[] = {p.landing_l_outer_deg, p.landing_r_outer_deg, p.taxi_outer_deg};
            for (int b = 0; b < FrameState::kNumBeams; ++b) {
                AcfBeam d;
                const double a = pd[b] / kRadToDeg, w = yw[b] / kRadToDeg;
                d.pos = {x[b], y[b], z[b]};
                d.dir = {std::cos(a) * std::sin(w), -std::sin(a), -std::cos(a) * std::cos(w)};
                d.halfDeg = outer[b];
                d.taxi = b == 2;
                beamDefs_.push_back(d);
            }
            xppLog("Beam rain: no landing or taxi lights found in the aircraft's files; using the light_* settings");
        }
    }

    // Beam segments: boxes along each beam, as wide as its cone there, from
    // beam_start_m to beam_length_m from the lamp, longer further out.
    segments_.clear();
    beamOn_.clear();
    lightOn_.clear();
    lampState_.clear();
    {
        const double s0 = std::max(p.beam_start_m, 0.5f);
        // Each box twice as long as the one before, at most 2 * kBeamMaxHalf,
        // end to end (no gaps) to the beam's full length: beam_length_m for
        // landing lights, beam_taxi_length_m for taxi and turnoff lights.
        // Landing lights come first, so if the boxes run out, the taxi
        // lights' far ends go first.
        for (size_t b = 0; b < beamDefs_.size(); ++b) {
            const double t = std::tan(clampd(beamDefs_[b].halfDeg, 2, 40) / kRadToDeg);
            const double s1 = std::max(static_cast<double>(beamDefs_[b].taxi ? p.beam_taxi_length_m : p.beam_length_m), s0 + 1);
            // Leave each later beam at least 3 boxes.
            const int later = 3 * static_cast<int>(beamDefs_.size() - b - 1);
            double a = s0;
            for (int k = 0; a < s1 && static_cast<int>(segments_.size()) < kMaxSegments - later; ++k) {
                const double h = std::min(0.5 * a, kBeamMaxHalf);
                const double d = a + h;
                a += 2 * h;
                // A square as large as the round cone's cross-section in the middle.
                const double r = clampd(0.886 * t * d, 0.3, kBeamMaxHalf);
                Segment sg = {static_cast<int>(b), d, h, r, 1.0, k, r, 0.0};
                // A taxi light under the fuselage (on the nose gear): the nose
                // blocks its light going up, so no rain above the lamp.
                if (beamDefs_[b].taxi && std::fabs(beamDefs_[b].pos.x) < 1.5) {
                    sg.vz = 0.5 * r;
                    sg.lift = -0.5 * r;
                }
                const double full = densityAt(sg) * segVolume(sg, p) * std::max(p.beam_density, 0.0f);
                if (full > kBeamCap) sg.thin = kBeamCap / full;
                sg.capped = full > kBeamCap;
                segments_.push_back(sg);
            }
        }
        // Taxi and turnoff lights: as many drops per cubic metre as the
        // landing lights' box at the same place, before the budget (their boxes are bigger, so
        // the cap thinned them more and they were invisible, v0.6.4), times
        // beam_taxi_brightness. Dimmer by fewer drops, not fainter ones:
        // drops much fainter than the landing lights' vanished (v0.6.6). Before
        // the budget, so the landing lights get what these no longer use.
        {
            std::vector<double> ref;
            for (const Segment& sg : segments_)
                if (!beamDefs_[sg.beam].taxi) {
                    if (static_cast<int>(ref.size()) <= sg.index) ref.resize(sg.index + 1, 0.0);
                    ref[sg.index] = std::max(ref[sg.index], sg.thin);
                }
            const double share = clampd(p.beam_taxi_brightness, 0, 1);
            for (Segment& sg : segments_) {
                if (!beamDefs_[sg.beam].taxi) continue;
                const double r = sg.index < static_cast<int>(ref.size()) && ref[sg.index] > 0 ? ref[sg.index] : sg.thin;
                const double full = densityAt(sg) * segVolume(sg, p) * std::max(p.beam_density, 0.0f);
                // At most twice the usual cap in one box.
                const double t = std::min({r, 2 * kBeamCap / std::max(full, 1.0), 1.0});
                sg.capped = t < 1;
                sg.thin = t * share;
            }
        }
        // Over the budget: thin the big far boxes (already capped), not the
        // near ones, so the rain close to the lights keeps its density; and
        // the dim far end of each beam more than its bright middle (by the
        // glow, so the drops fade out with the light).
        {
            double gp = 1e-6, gpt = 1e-6;
            for (double d = 0; d <= std::max(p.beam_length_m, p.beam_taxi_length_m); d += 1.0) {
                gp = std::max(gp, glow(d, p));
                gpt = std::max(gpt, glow(d, p, true));
            }
            for (Segment& sg : segments_)
                if (sg.capped) {
                    const bool tx = beamDefs_[sg.beam].taxi;
                    sg.thin *= clampd(glow(sg.d, p, tx) / (tx ? gpt : gp), 0.05, 1);
                }
        }
        auto drops = [&](const Segment& sg) {
            return densityAt(sg) * segVolume(sg, p) * std::max(p.beam_density, 0.0f) * sg.thin;
        };
        double total = 0, capped = 0;
        for (const Segment& sg : segments_) {
            total += drops(sg);
            if (sg.capped) capped += drops(sg);
        }
        if (total > kBeamTotal) {
            const double k = capped > 0 ? clampd((kBeamTotal - (total - capped)) / capped, 0.1, 1) : 1;
            for (Segment& sg : segments_)
                if (sg.capped || capped <= 0) sg.thin *= capped > 0 ? k : kBeamTotal / total;
            total = 0;
            for (const Segment& sg : segments_) total += drops(sg);
        }
        xppLog("Beam rain: %d beam(s) in %d boxes, up to %.0f drops", static_cast<int>(beamDefs_.size()),
               static_cast<int>(segments_.size()), std::min(total, kBeamTotal));
    }

    marker_ = markerPath_ = marker.u8string();
    framesSinceLoad_ = fallingFrames_ = 0;

    for (int i = 0; i < mainUsed_; ++i) {
        std::string objLines;
        const std::string mainPss = mainSystem(tex, p, main_[i], mainUsed_, objLines);
        const bool ok = load(main_[i], dir, gen + "_main" + (i ? std::to_string(i + 1) : std::string()), mainPss, objLines);
        if (!ok && i == 0) return;
    }
    xppLog("Main %s: up to %.0f near and %.0f far, in %d system(s)", snow_ ? "snow" : "rain", p.particle_count,
           p.particle_far_count, mainUsed_);
    if (distantUsed_ > 0) {
        const Params d = distantParams(p);
        for (int i = 0; i < distantUsed_; ++i) {
            std::string objLines;
            const std::string pss = mainSystem(tex, d, distant_[i], distantUsed_, objLines);
            load(distant_[i], dir, gen + "_distant" + std::to_string(i + 1), pss, objLines);
        }
        xppLog("Distant snow: up to %.0f flakes to %.0f m and %.0f to %.0f m, in %d system(s)", d.particle_count,
               d.particle_box_m, d.particle_far_count, d.particle_far_box_m, distantUsed_);
    }
    int beamsLoaded = 0;
    for (size_t i = 0; i < segments_.size(); ++i) {
        std::string lines;
        const std::string pss = beamSystem(tex, p, segments_[i], lines);
        if (load(beams_[i], dir, gen + "_beam" + std::to_string(i), pss, lines)) ++beamsLoaded;
    }
    xppLog("Particle rain loaded (%s), plus %d of %d light beam segments", gen.c_str(), beamsLoaded,
           static_cast<int>(segments_.size()));
    lastState_ = -1;

    // Water dripping off the aircraft (rain only), from the edges found in
    // its 3D model when its lights were read.
    dripEdges_.clear();
    dripLife_.clear();
    if (p.drips != 0 && !snow_) {
        std::vector<DripEdge> all;
        double ground = -2;
        try {
            if (!lightsScanned) acfLights_.scan(kMaxBeams, retry);
            all = acfLights_.drips();
            ground = acfLights_.groundY();
        } catch (...) {
            xppLog("Could not read the aircraft's 3D model for dripping water");
        }
        const double fall = std::max(p.drip_fall_mps, 0.5f);
        for (const DripEdge& e : all) {
            if (static_cast<int>(dripEdges_.size()) >= kMaxDrips) break;
            if (e.area < p.drip_min_area_m2) continue;
            dripEdges_.push_back(e);
            // Long enough to fall to the ground (the model's lowest point,
            // its wheels); drops below it are hidden by the ground.
            const double h = std::max(0.5 * (e.a.y + e.b.y) - ground, 0.3);
            dripLife_.push_back(clampd(1.5 * h / fall, 0.2, 6.0));
        }
        int loaded = 0;
        for (size_t i = 0; i < dripEdges_.size(); ++i) {
            std::string lines;
            const std::string pss = dripSystem(tex, p, i, lines);
            if (load(drips_[i], dir, gen + "_drip" + std::to_string(i), pss, lines)) ++loaded;
        }
        xppLog("Dripping water: %d of %d place(s) loaded (of %d found in the model; drip_min_area_m2 %.1f)", loaded,
               static_cast<int>(dripEdges_.size()), static_cast<int>(all.size()), p.drip_min_area_m2);
    }

    // Drifting snow (rain or snow falling or not: it is the snow on the
    // ground), as streaks along its motion, so always the streak texture.
    if (pIn.drifting_snow != 0) {
        std::string driftTex = tex;
        if (snow_) {
            driftTex = gen + "_streak.png";
            if (!writeStreakTexture(dir + driftTex)) driftTex = tex;
        }
        std::string lines;
        const std::string pss = driftSystem(driftTex, pIn, lines);
        xppLog("Drifting snow %s", load(drift_, dir, gen + "_drift", pss, lines) ? "loaded" : "NOT loaded");
    }

    // Snow on the aircraft: loaded once per aircraft (and kept through
    // restarts for rain or snow).
    if (pIn.snow_shell != 0) {
        try {
            acfLights_.scan(kMaxBeams, false); // only reads the files if not done yet
        } catch (...) {
            xppLog("Snow on the aircraft: could not read the aircraft's 3D model");
        }
        // Another aircraft (or other shell settings): the old one goes; the
        // new one loads once it is cold enough to snow (or for the test), see updateShell().
        if (acfLights_.shellKey() != shellLoadedKey_) unloadShell();
        shellDir_ = dir;
    } else {
        unloadShell();
        shellDir_.clear();
    }
}

// ------------------------------------------------------------- snow on the aircraft

namespace {

// Snow: white with a faint blue, soft lumps (tiles every 2 m on the shell).
bool writeSnowTexture(const std::string& path)
{
    const int n = 128;
    std::vector<unsigned char> rgba(static_cast<size_t>(n * n * 4));
    auto h = [](int x, int y) {
        uint32_t v = static_cast<uint32_t>(x & 127) * 73856093u ^ static_cast<uint32_t>(y & 127) * 19349663u;
        v ^= v >> 13;
        v *= 0x5bd1e995u;
        v ^= v >> 15;
        return (v & 0xffffu) / 65535.0;
    };
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            // Two octaves of smooth noise that tile (periods 16 and 4 pixels).
            double v = 0;
            for (int o = 0; o < 2; ++o) {
                const int c = o == 0 ? 16 : 4;
                const int x0 = x / c, y0 = y / c;
                const double fx = (x % c + 0.5) / c, fy = (y % c + 0.5) / c;
                const int m = n / c;
                const double a = h((x0) % m, (y0) % m), b = h((x0 + 1) % m, (y0) % m), cc = h((x0) % m, (y0 + 1) % m),
                             d = h((x0 + 1) % m, (y0 + 1) % m);
                const double sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
                v += (o == 0 ? 0.7 : 0.3) * ((a * (1 - sx) + b * sx) * (1 - sy) + (cc * (1 - sx) + d * sx) * sy);
            }
            const double l = 0.88 + 0.12 * v;
            unsigned char* p = &rgba[static_cast<size_t>((y * n + x) * 4)];
            p[0] = static_cast<unsigned char>(std::lround(255 * l * 0.96));
            p[1] = static_cast<unsigned char>(std::lround(255 * l * 0.98));
            p[2] = static_cast<unsigned char>(std::lround(255 * l));
            p[3] = 255;
        }
    return writePng(path, n, n, rgba);
}

} // namespace

void ParticleRain::loadShell(const std::string& dir, const Params& p)
{
    (void)p;
    const std::vector<ShellPart>& parts = acfLights_.shellParts();
    shellLoadedKey_ = acfLights_.shellKey();
    shellInit_ = false; // a new aircraft: decide again whether it starts snowed on
    if (parts.empty()) {
        xppLog("Snow on the aircraft: no shell (nothing found to put snow on, or the model could not be read)");
        return;
    }
    if (!writeSnowTexture(dir + "xpp_snow.png")) xppLog("Snow on the aircraft: could not write its texture");
    char sys[2048] = {0};
    XPLMGetSystemPath(sys);
    const std::string root = sys;
    const auto t0 = std::chrono::steady_clock::now();
    long faces = 0;
    for (const ShellPart& sp : parts) {
        std::string rel = dir + sp.file;
        if (rel.compare(0, root.size(), root) == 0) rel = rel.substr(root.size());
        xppLog("Loading %s", rel.c_str());
        System s;
        s.refNames = shellRefs_.refNames;
        s.values.assign(s.refNames.size(), 0.0f);
        s.forceSpace = kSpaceAcfExterior; // part of the aircraft: X-Plane moves it with it, if it can
        s.obj = XPLMLoadObject(rel.c_str());
        if (!s.obj) {
            xppLog("X-Plane could not load %s", rel.c_str());
            continue;
        }
        show(s, true);
        if (!s.inst) {
            XPLMUnloadObject(s.obj);
            continue;
        }
        shell_.push_back(std::move(s));
        shellOffset_.push_back(sp.offset);
        faces += sp.tris;
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    xppLog("Snow on the aircraft: %d of %d part(s) loaded, %ld faces, in %.0f ms", static_cast<int>(shell_.size()),
           static_cast<int>(parts.size()), faces, ms);
}

void ParticleRain::unloadShell()
{
    for (System& s : shell_) unload(s);
    shell_.clear();
    shellOffset_.clear();
    shellLoadedKey_.clear();
}


void ParticleRain::stop(bool keepShell)
{
    // A normal stop is not a crash.
    if (!marker_.empty()) {
        std::error_code ec;
        fs::remove(fs::u8path(marker_), ec);
        marker_.clear();
    }
    markerPath_.clear();
    for (System& s : main_) unload(s);
    for (System& s : distant_) unload(s);
    for (System& s : beams_) unload(s);
    for (System& s : drips_) unload(s);
    unload(drift_);
    if (!keepShell) unloadShell();
}

namespace {

Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 scale(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double len(const Vec3& a) { return std::sqrt(dot(a, a)); }

// Object -> local rotation of an instance with heading psi, pitch theta and
// roll phi (degrees), as X-Plane draws objects: Ry(-psi) * Rx(theta) * Rz(-phi).
Vec3 rotate(double psi, double theta, double phi, const Vec3& v)
{
    const double h = -psi / kRadToDeg, p = theta / kRadToDeg, r = -phi / kRadToDeg;
    const Vec3 a = {std::cos(r) * v.x - std::sin(r) * v.y, std::sin(r) * v.x + std::cos(r) * v.y, v.z};
    const Vec3 b = {a.x, std::cos(p) * a.y - std::sin(p) * a.z, std::sin(p) * a.y + std::cos(p) * a.z};
    return {std::cos(h) * b.x + std::sin(h) * b.z, b.y, -std::sin(h) * b.x + std::cos(h) * b.z};
}

// The fuselage as a box around the aircraft's reference point: how far it
// reaches ahead (front) and behind (back), half its width and height (m).
struct Fuselage {
    double front, back, hw, hh;
    const char* lengthFrom;
    double eye; // pilot's eyes ahead of the reference point (m), 0 = unknown
};

Fuselage fuselageOf(const FrameState& f, const Params& p)
{
    Fuselage fu = {};
    double hl;
    if (p.cabin_half_length_m > 0) {
        hl = p.cabin_half_length_m;
        fu.lengthFrom = "cabin_half_length_m";
    } else if (f.acfSizeZ >= 2 && f.acfSizeZ <= 80) {
        hl = f.acfSizeZ;
        fu.lengthFrom = "X-Plane's acf_size_z";
    } else {
        hl = 20;
        fu.lengthFrom = "the default";
    }
    // The nose: a little ahead of the pilot's eyes, if X-Plane says where they are
    // (in metres or feet; they are always ahead of the reference point).
    fu.back = hl;
    fu.front = hl;
    fu.eye = std::fabs(f.eyeZ);
    if (fu.eye > hl) fu.eye *= 0.3048;
    if (fu.eye > 0.5 && fu.eye < hl) fu.front = std::min(hl, fu.eye + std::max(p.cabin_nose_m, 0.0f));
    else fu.eye = 0;
    fu.hw = std::max(p.cabin_half_width_m, 0.5f);
    fu.hh = std::max(p.cabin_half_height_m, 0.5f);
    return fu;
}

// SDK 4.4 (X-Plane 12.4.4+) lets an instance ride on the aircraft: X-Plane
// then moves it with the aircraft itself. Looked up at run time, so the
// plugin still loads in older X-Plane 12 (it then stays in the world).
typedef void (*SetCoordSpaceFn)(XPLMInstanceRef instance, int space, int aircraftIndex);
SetCoordSpaceFn gSetCoordSpace = nullptr;
bool gSetCoordSpaceLooked = false;
int gLoggedSpace = -1;

// This frame: the space to place the instances in, and the aircraft's
// position (its CG, local coordinates) and body axes, to convert to it.
struct Attach {
    int space = kSpaceWorld;
    Vec3 pos, right, up, back;
} gAttach;

} // namespace

// Positions a system's instance at pos with the given orientation, and hands
// it its dataref values.
void ParticleRain::place(System& s, const Vec3& pos, double psi, double theta, double phi)
{
    if (!s.inst) return;
    const int wantSpace = s.forceSpace >= 0 && gSetCoordSpace ? s.forceSpace : gAttach.space;
    if (s.space != wantSpace && gSetCoordSpace) {
        gSetCoordSpace(s.inst, wantSpace, 0);
        s.space = wantSpace;
    }
    Vec3 at = pos;
    if (s.space != kSpaceWorld) {
        // The same place and orientation, in the aircraft's body axes
        // (x right wing, y up, z tail) from its CG.
        const Vec3 d = sub(pos, gAttach.pos);
        at = {dot(d, gAttach.right), dot(d, gAttach.up), dot(d, gAttach.back)};
        const Vec3 X = rotate(psi, theta, phi, {1, 0, 0}), Y = rotate(psi, theta, phi, {0, 1, 0}),
                   Z = rotate(psi, theta, phi, {0, 0, 1});
        auto body = [](const Vec3& v) { return Vec3{dot(v, gAttach.right), dot(v, gAttach.up), dot(v, gAttach.back)}; };
        const Vec3 Xl = body(X), Yl = body(Y), Zl = body(Z);
        // Inverse of rotate(): Z = (-sin psi cos theta, -sin theta, cos psi cos theta),
        // X.y = cos theta sin(-phi), Y.y = cos theta cos(-phi).
        theta = -std::asin(clampd(Zl.y, -1, 1)) * kRadToDeg;
        psi = std::atan2(-Zl.x, Zl.z) * kRadToDeg;
        phi = -std::atan2(Xl.y, Yl.y) * kRadToDeg;
    }
    XPLMDrawInfo_t di = {};
    di.structSize = sizeof(di);
    di.x = static_cast<float>(at.x);
    di.y = static_cast<float>(at.y);
    di.z = static_cast<float>(at.z);
    di.heading = static_cast<float>(psi);
    di.pitch = static_cast<float>(theta);
    di.roll = static_cast<float>(phi);
    XPLMInstanceSetPosition(s.inst, &di, s.values.data());
}

// Same, with the forward axis (-z, which unaimed emitters fire along) along u.
void ParticleRain::place(System& s, const Vec3& pos, const Vec3& u)
{
    const double h = std::sqrt(u.x * u.x + u.z * u.z);
    double psi = 0, theta = 0;
    if (h + std::fabs(u.y) > 1e-3) {
        psi = std::atan2(u.x, -u.z) * kRadToDeg;
        theta = std::atan2(u.y, h) * kRadToDeg;
    }
    place(s, pos, psi, theta, 0);
}

namespace {

// An orientation for a rain box: its z runs the way the rain moves relative
// to the camera, so a hole along z keeps drops from passing somewhere. The
// roll lines the fuselage up with the box's y (alongX = false) or x (true).
struct BoxFrame {
    double psi, theta, phi;
    Vec3 X, Y, Z;
};

// along: what to line up with x or y (default: the fuselage).
BoxFrame boxFrame(const FrameState& f, const Vec3& u, bool alongX, const Vec3* along = nullptr)
{
    Vec3 r = sub(u, f.cameraVel);
    if (len(r) < 0.1) r = {0, -1, 0};
    const Vec3 F = scale(r, 1.0 / len(r));
    const Vec3 fwd = scale(f.acfBack, -1);
    BoxFrame b;
    b.psi = std::hypot(F.x, F.z) > 1e-3 ? std::atan2(F.x, -F.z) * kRadToDeg : std::atan2(fwd.x, -fwd.z) * kRadToDeg;
    b.theta = std::asin(clampd(F.y, -1, 1)) * kRadToDeg;
    const Vec3 R0 = rotate(b.psi, b.theta, 0, {1, 0, 0}), U0 = rotate(b.psi, b.theta, 0, {0, 1, 0});
    const Vec3 al = along ? *along : fwd;
    Vec3 a = sub(al, scale(F, dot(al, F)));
    if (len(a) < 0.2) a = sub(Vec3{0, 1, 0}, scale(F, F.y));
    // Rolled by phi, y = sin(phi) R0 + cos(phi) U0 and x = cos(phi) R0 - sin(phi) U0.
    b.phi = len(a) < 1e-3 ? 0.0
            : alongX    ? std::atan2(-dot(a, U0), dot(a, R0)) * kRadToDeg
                        : std::atan2(dot(a, R0), dot(a, U0)) * kRadToDeg;
    b.X = rotate(b.psi, b.theta, b.phi, {1, 0, 0});
    b.Y = rotate(b.psi, b.theta, b.phi, {0, 1, 0});
    b.Z = rotate(b.psi, b.theta, b.phi, {0, 0, 1});
    return b;
}

// The fuselage's outline seen down a box's z, relative to point c.
struct Outline {
    double xmin = 1e9, xmax = -1e9, ymin = 1e9, ymax = -1e9;
};

Outline outline(const FrameState& f, const Fuselage& fu, const BoxFrame& b, const Vec3& c)
{
    Outline o;
    for (int i = 0; i < 8; ++i) {
        const Vec3 corner = add(f.acfPos, add(scale(f.acfRight, (i & 1) ? fu.hw : -fu.hw),
                                              add(scale(f.acfUp, (i & 2) ? fu.hh : -fu.hh),
                                                  scale(f.acfBack, (i & 4) ? fu.back : -fu.front))));
        const Vec3 d = sub(corner, c);
        o.xmin = std::min(o.xmin, dot(d, b.X));
        o.xmax = std::max(o.xmax, dot(d, b.X));
        o.ymin = std::min(o.ymin, dot(d, b.Y));
        o.ymax = std::max(o.ymax, dot(d, b.Y));
    }
    return o;
}

// Sets one layer's datarefs (see layerEmitters) for a box of half-size B with
// the hole |x| < w, y0 < y < y1, filled again beyond z = zc (y0 <= 0 <= y1).
// rate = particles per second per m^3.
void setLayer(float* v, int base, double B, double rate, double w, double y0, double y1, double zc)
{
    w = clampd(w, 0, B);
    y0 = clampd(y0, -B, B);
    y1 = clampd(y1, y0, B);
    const double depth = 2 * B;
    v[base] = static_cast<float>(rate * (B - w) * 2 * B * depth);
    v[base + 1] = static_cast<float>(rate * 2 * w * (y0 + B) * depth);
    v[base + 2] = static_cast<float>(rate * 2 * w * (B - y1) * depth);
    v[base + 3] = static_cast<float>(w / B);
    v[base + 4] = static_cast<float>((y0 + B) / (2 * B));
    v[base + 5] = static_cast<float>((y1 + B) / (2 * B));
    zc = clampd(zc, -B, B);
    v[base + 6] = static_cast<float>(rate * 2 * w * std::max(0.0, -y0) * (B - zc));
    v[base + 7] = static_cast<float>(rate * 2 * w * std::max(0.0, y1) * (B - zc));
    v[base + 8] = static_cast<float>((zc + B) / (2 * B));
}

// The drops fly along u (in the world): the emitters get it in the box's
// frame, as heading + 180 and pitch + 90.
void setAim(float* v, const BoxFrame& b, const Vec3& u)
{
    const double ux = dot(u, b.X), uy = dot(u, b.Y), uz = dot(u, b.Z);
    v[kHeading] = static_cast<float>(std::atan2(ux, -uz) * kRadToDeg + 180.0);
    v[kPitch] = static_cast<float>(std::atan2(uy, std::hypot(ux, uz)) * kRadToDeg + 90.0);
}

} // namespace

// The main rain around the camera: each layer leaves out a hole along the
// way the rain moves past the camera, around the camera and, in cockpit and
// cabin views, around the fuselage, so no drop starts where it would pass
// you or fall inside the aircraft.
void ParticleRain::updateMain(System& s, int share, const FrameState& f, const Params& p, const Vec3& u,
                              float rateScale, float look, double agl)
{
    if (!s.inst) return;
    float* v = s.values.data();
    v[kSpeed] = static_cast<float>(len(u));
    const float night = std::min(std::max(p.particle_night_visibility, 0.0f), 1.0f);
    v[kAlpha] = (night + (1.0f - night) * f.daylight) * look;

    const BoxFrame b = boxFrame(f, u, false);
    const double nearB = std::max(p.particle_box_m, 1.0f);
    const double farB = std::max(p.particle_far_box_m, static_cast<float>(nearB) * 1.5f);
    const double c = clampd(p.particle_core_m, 0, nearB * 0.9);
    // Move the boxes toward where the camera looks, so the rain is in front
    // of you rather than behind your head or inside the aircraft, and when
    // moving a little ahead, where the rain comes from. Only along y and z:
    // the hole is symmetric in x around the origin.
    const double reach = 0.6 * nearB;
    double sy = dot(f.look, b.Y) * reach, sz = dot(f.look, b.Z) * reach;
    const double speed = len(f.cameraVel);
    if (speed > 1.0) sz += dot(f.cameraVel, b.Z) * reach / speed;
    const bool distant = agl >= 0;
    if (distant) {
        // Near the ground half of these big boxes would be below it: move them up.
        const double lift = clampd(nearB - agl, 0, reach);
        sy = clampd(sy + b.Y.y * lift, -reach, reach);
        sz += b.Z.y * lift;
    }
    sz = clampd(sz, -reach, reach);
    Vec3 origin = add(f.camera, add(scale(b.Y, sy), scale(b.Z, sz)));
    // The camera, relative to the origin, is at x = 0, y = -sy.
    double w = c, y0 = -sy - c, y1 = -sy + c;

    const Fuselage fu = fuselageOf(f, p);
    const bool inside = f.insideView && len(sub(f.camera, f.acfPos)) < std::max(fu.front, fu.back) + 10;
    if (inside) {
        const Outline o = outline(f, fu, b, origin);
        // Centre the boxes on the fuselage in x.
        const double cx = 0.5 * (o.xmin + o.xmax);
        origin = add(origin, scale(b.X, cx));
        // The camera is inside the fuselage: the hole needs no extra room for it.
        w = std::max(0.5 * (o.xmax - o.xmin), std::fabs(cx) + 0.5);
        y0 = std::min(o.ymin, -sy - 0.5);
        y1 = std::max(o.ymax, -sy + 0.5);
        if (distant) { // but its big flakes keep their distance in here too
            w = std::max(w, std::fabs(cx) + c);
            y0 = std::min(y0, -sy - c);
            y1 = std::max(y1, -sy + c);
        }
        // Snowflakes leave up to snow_flutter_deg off the box's z (rain only
        // 9 deg, which the hole needs no room for): widen the hole by how far
        // a flake can stray sideways in its life, or through the box.
        if (snow_) {
            const double travel = std::min(len(u) * std::max(p.particle_life_s, 0.1f), 2 * nearB);
            const double m = std::min(0.3 + std::tan((gSpreadDeg + 2) / kRadToDeg) * travel, 8.0);
            w += m;
            y0 -= m;
            y1 += m;
        }
    }
    if (static_cast<int>(inside) != lastInside_) {
        lastInside_ = inside;
        if (inside)
            xppLog("Inside the aircraft: no rain within a fuselage reaching %.1f m ahead of the aircraft's reference point "
                   "and %.1f m behind (length from %s, acf_size_z = %.1f; nose from %s, acf_peZ = %.2f), %.1f m "
                   "wide, %.1f m high",
                   fu.front, fu.back, fu.lengthFrom, f.acfSizeZ, fu.eye > 0 ? "the pilot's eyes" : "the length",
                   f.eyeZ, 2 * fu.hw, 2 * fu.hh);
    }

    // This system's share.
    const double nearCount = clampd(p.particle_count / share, 0, kMaxParticles);
    const double farCount = clampd(p.particle_far_count / share, 0, kMaxParticles);
    // X-Plane starts each frame's drops at the same spots in the box, so drops
    // fell one after another down the same lines. A random shift every frame
    // scatters them; the hole moves with the camera's spot and widens by the
    // sideways shift, so nothing passes through the camera.
    const double jx = jitter(distant ? 0.1 * nearB : std::min(1.5, 0.15 * nearB)), jy = jitter(0.25 * nearB), jz = jitter(0.25 * nearB);
    origin = add(origin, add(scale(b.X, jx), add(scale(b.Y, jy), scale(b.Z, jz))));
    w += std::fabs(jx);
    y0 -= jy;
    y1 -= jy;
    double camY = -sy - jy; // the camera, relative to the shifted origin

    // The hole runs right through the boxes, also far upwind, where nothing
    // that starts lives to reach the camera or the fuselage: with slanting
    // snow, a wide empty gap on the windward side. Fill it again from zc,
    // past the furthest a particle goes in its life (drops move along -z).
    const double reachMax = len(sub(u, f.cameraVel)) * std::max(p.particle_life_s, 0.1f) * (1 + gLifeVar) *
                            (1 + gSpeedVar);
    double zEdge = dot(sub(f.camera, origin), b.Z) + c;
    if (inside)
        for (int i = 0; i < 8; ++i) {
            const Vec3 corner = add(f.acfPos, add(scale(f.acfRight, (i & 1) ? fu.hw : -fu.hw),
                                                  add(scale(f.acfUp, (i & 2) ? fu.hh : -fu.hh),
                                                      scale(f.acfBack, (i & 4) ? fu.back : -fu.front))));
            zEdge = std::max(zEdge, dot(sub(corner, origin), b.Z));
        }
    const double zc = zEdge + reachMax + 0.5;
    if (zc < farB) {
        // The fill comes in two parts, below and above y = 0, which must be
        // in the hole: if it isn't, move the boxes along y until it is.
        const double dy = y0 > 0 ? y0 + 0.01 : y1 < 0 ? y1 - 0.01 : 0.0;
        origin = add(origin, scale(b.Y, dy));
        y0 -= dy;
        y1 -= dy;
        camY -= dy;
    }
    setLayer(v, kNear, nearB, rateScale * nearCount / std::pow(2 * nearB, 3.0), w, y0, y1, zc);
    // The far layer is sparse, so it may overlap the near box; it only keeps a
    // little further from the camera, where its wider streaks would look bold.
    const double c2 = std::min(nearB, 2 * c);
    setLayer(v, kFar, farB, rateScale * farCount / std::pow(2 * farB, 3.0), std::max(w, c2 + std::fabs(jx)),
             std::min(y0, camY - c2), std::max(y1, camY + c2), zc);
    setAim(v, b, u);
    place(s, origin, b.psi, b.theta, b.phi);
}

// X-Plane fades a light's brightness up and down when it is switched. The
// rain switches at once: on as soon as the brightness rises, off as soon as
// it falls; a light that holds steady (a dimmed lamp) counts as on after a
// moment. Called once per segment, but only the beam's first segment of a
// frame updates the state (segments of one beam follow each other).
bool ParticleRain::lightIsOn(size_t beam, float ratio)
{
    if (lightOn_.size() != beamDefs_.size()) {
        lightOn_.assign(beamDefs_.size(), -1);
        steady_.assign(beamDefs_.size(), 0);
        lastRatio_.assign(beamDefs_.size(), 0.0f);
        lightFrame_.assign(beamDefs_.size(), -1);
        onFrames_.assign(beamDefs_.size(), 0);
    }
    if (beam >= lightOn_.size()) return ratio > kLightOn;
    if (lightFrame_[beam] == frame_) return lightOn_[beam] == 1;
    lightFrame_[beam] = frame_;
    const float last = lastRatio_[beam];
    lastRatio_[beam] = ratio;
    const float step = 0.003f;
    int& on = lightOn_[beam];
    if (ratio <= kLightOn) {
        on = 0;
        steady_[beam] = 0;
    } else if (ratio < last - step) {
        on = 0;
        steady_[beam] = 0;
    } else if (ratio > last + step) {
        on = 1;
        steady_[beam] = 0;
    } else if (on < 0 || ++steady_[beam] > 20) {
        on = 1;
    }
    onFrames_[beam] = on == 1 ? onFrames_[beam] + 1 : 0;
    return on == 1;
}

// How bright beam rain is d metres from the lamp, before scaling:
// beam_near_brightness at the lamp, rising (half way at beam_rise_m), then
// fading with beam_falloff_m.
double ParticleRain::glow(double d, const Params& p, bool taxi)
{
    const double rise = std::max(taxi ? p.beam_taxi_rise_m : p.beam_rise_m, 0.1f), fall = std::max(p.beam_falloff_m, 1.0f);
    const double up = (d / rise) * (d / rise);
    const double nearShare = clampd(p.beam_near_brightness, 0, 1);
    return (nearShare + (1.0 - nearShare) * up / (1.0 + up)) / (1.0 + (d / fall) * (d / fall));
}

double ParticleRain::jitter(double a)
{
    static std::mt19937 rng(20261208u);
    return std::uniform_real_distribution<double>(-a, a)(rng);
}

void ParticleRain::update(const FrameState& f, const Params& pIn)
{
    // Rain or snow: when the weather has turned the other way for 2 seconds
    // (with some hysteresis), ask for a restart with the other particles.
    {
        const bool wantSnow = snow_ ? f.snowMix > 0.4f : f.snowMix > 0.6f;
        if (wantSnow != snow_) {
            if (++modeFrames_ > 120 && !restartWanted_) {
                restartWanted_ = true;
                xppLog("Precipitation turned to %s (outside %.1f C): restarting the particles", wantSnow ? "snow" : "rain",
                       f.dbgTempC);
            }
        } else {
            modeFrames_ = 0;
        }
        lastSnowMix_ = f.snowMix;
    }
    const Params p = effective(pIn);
    ++frame_;

    // attach_to_aircraft: the instances ride on the aircraft (X-Plane 12.4.4+).
    {
        const int want = static_cast<int>(std::lround(clampd(pIn.attach_to_aircraft, 0, 2)));
        if (!gSetCoordSpaceLooked) {
            gSetCoordSpaceLooked = true;
            gSetCoordSpace = reinterpret_cast<SetCoordSpaceFn>(XPLMFindSymbol("XPLMInstanceSetCoordinateSpace"));
            if (!gSetCoordSpace)
                xppLog("This X-Plane has no XPLMInstanceSetCoordinateSpace (needs 12.4.4 or newer): rain and the "
                       "snow on the aircraft are placed in the world every frame (attach_to_aircraft has no effect)");
        }
        const int space = !gSetCoordSpace || want == 0 ? kSpaceWorld
                          : want == 1                  ? kSpaceAcfExterior
                                                       : kSpaceAcfInterior;
        if (space != gLoggedSpace) {
            gLoggedSpace = space;
            xppLog("Rain instances: %s", space == kSpaceWorld        ? "placed in the world"
                                         : space == kSpaceAcfExterior ? "attached to the aircraft (exterior space)"
                                                                      : "attached to the aircraft (interior space)");
        }
        gAttach.space = space;
        gAttach.pos = f.acfPos;
        gAttach.right = f.acfRight;
        gAttach.up = f.acfUp;
        gAttach.back = f.acfBack;
    }
    {
        const double now = XPLMGetElapsedTime();
        if (lastTime_ >= 0) frameDt_ = clampd(now - lastTime_, 1.0 / 240, 0.25);
        lastTime_ = now;
    }
    if (p.beam_rain != 0) AircraftLights::watch();
    updateShell(f, pIn); // (also when no rain is loaded)
    if (!main_[0].inst) {
        status_ = blocked_ ? "Now: off after a crash - click Reload settings to load the particles"
                           : "Now: particles not loaded (see Log.txt)";
        return;
    }
    const float life = std::max(p.particle_life_s, 0.1f);
    const float precip = p.enabled != 0 ? f.precip : 0.0f;
    // How hard it rains, from X-Plane's precipitation (0..1): the share of
    // the most drops (a curve, so light rain still shows and heavy rain is
    // the densest) and how opaque they are (drizzle's small drops are faint;
    // snow keeps full opacity).
    const float amount = precip > 0 ? std::pow(precip, clampd(p.rain_density_curve, 0.2, 2)) : 0.0f;
    // The light beams: gentler, as light rain must still show in them.
    const float beamAmount = precip > 0 ? std::pow(precip, 0.8f) : 0.0f;
    const float lightA = static_cast<float>(clampd(p.rain_light_opacity, 0, 1));
    const float look = precip <= 0 ? 0.0f : snow_ ? 1.0f : (lightA + (1 - lightA) * std::sqrt(precip)) * (1 - f.snowMix) + f.snowMix;
    {
        const int band = precip <= 0 ? 0 : precip < 0.15f ? 1 : precip < 0.4f ? 2 : precip < 0.7f ? 3 : 4;
        static const char* names[] = {"none", "very light", "light", "medium", "heavy"};
        char text[160];
        if (precip <= 0)
            std::snprintf(text, sizeof(text), "Now: nothing falling (%.0f C)", f.dbgTempC);
        else
            std::snprintf(text, sizeof(text), "Now: %s %s (X-Plane %.2f), %.0f%% of full, ~%.0f particles", names[band],
                          snow_ ? "snow" : "rain", precip, 100 * amount,
                          amount * (std::max(p.particle_count, 0.0f) + std::max(p.particle_far_count, 0.0f) +
                                    (distantUsed_ > 0 ? std::max(p.snow_mid_count, 0.0f) + std::max(p.snow_distant_count, 0.0f) : 0.0f)));
        status_ = text;
        if (band != loggedBand_) {
            loggedBand_ = band;
            xppLog("Intensity: %s (X-Plane precipitation %.2f): %.0f%% of the drops, %.0f%% opacity, falling %.1f m/s",
                   names[band], precip, 100 * amount, 100 * look, snow_ ? f.snowFall : f.fallSpeed);
        }
    }

    // Running fine for a while (including emitting, if it rains): not a crash.
    // Without rain or snow the marker goes too, so X-Plane closing badly much
    // later isn't blamed on the particles; it is back for their first rain.
    const int kProven = 600;
    if (!markerPath_.empty() && fallingFrames_ <= kProven) {
        ++framesSinceLoad_;
        if (precip > 0) {
            if (marker_.empty()) {
                std::ofstream(fs::u8path(markerPath_)) << "XPParticles v" XPP_VERSION " was starting rain or snow\n";
                marker_ = markerPath_;
            }
            ++fallingFrames_;
        }
        if (!marker_.empty() && (precip > 0 ? fallingFrames_ > kProven : framesSinceLoad_ > kProven)) {
            std::error_code ec;
            fs::remove(fs::u8path(marker_), ec);
            marker_.clear();
        }
    }

    // Particle velocity in the world: falling and drifting with the wind,
    // plus a share of the camera's reverse velocity so that streaks line up
    // with the flight path (radiating from ahead) rather than vertical. The
    // share grows with speed, from streak_align when slow to
    // streak_align_fast at streak_fast_mps: at speed the rain comes at you.
    const double camSpeed = len(f.cameraVel);
    const double ramp = clampd((camSpeed - 5.0) / std::max(p.streak_fast_mps - 5.0, 1.0), 0, 1);
    const double k = std::max(p.streak_align, 0.0f) +
                     (std::max(p.streak_align_fast, 0.0f) - std::max(p.streak_align, 0.0f)) * ramp * ramp * (3 - 2 * ramp);
    // Our drops fall faster than real ones (rain_fall_mps against ~9 m/s),
    // so the wind is scaled alike to keep the real slant; snow as it is.
    const double windK = std::max(p.wind_scale, 0.0f) *
                         (snow_ ? 1.0 : 1.0 + (std::max(p.rain_fall_mps, 1.0f) / 9.0 - 1.0) * (1.0 - f.snowMix));
    // Snow falls at its own speed, however much rain is mixed in.
    const double fall = snow_ ? f.snowFall : f.fallSpeed;
    // Flakes leave up to gSpreadDeg off their path: in snow, keep the wind
    // from laying the path so flat that some of them would rise (at least
    // the spread + 5 deg below level). The aircraft's own motion is not
    // limited: at speed the snow comes at you.
    double wk = windK;
    if (snow_) {
        const double wh = std::hypot(f.wind.x, f.wind.z) * windK;
        const double maxH = fall / std::tan((gSpreadDeg + 5) / kRadToDeg);
        if (wh > maxH) wk = windK * maxH / wh;
    }
    const Vec3 u = {wk * f.wind.x - k * f.cameraVel.x, wk * f.wind.y - fall - k * f.cameraVel.y,
                    wk * f.wind.z - k * f.cameraVel.z};
    {
        // Log the wind as it changes (every 2 m/s or 20 degrees), to check it is read.
        const double ws = std::hypot(f.wind.x, f.wind.z);
        const double from = std::fmod(std::atan2(f.wind.x, -f.wind.z) * kRadToDeg + 180.0 + 360.0, 360.0);
        const double dFrom = std::fabs(std::remainder(from - loggedWindFrom_, 360.0));
        if (loggedWind_ < 0 || std::fabs(ws - loggedWind_) > 2.0 || (ws > 1.0 && dFrom > 20.0)) {
            loggedWind_ = ws;
            loggedWindFrom_ = from;
            xppLog("Wind at the aircraft: %.1f m/s (%.0f kt) from %03.0f deg; rain leans %.0f deg from vertical",
                   ws, ws * 1.94384, from, std::atan2(windK * ws, std::max(fall, 0.1)) * kRadToDeg);
        }
    }
    const float speed = static_cast<float>(len(u));

    // --- Main rain: lit by the sky; at night only particle_night_visibility
    // of it shows (X-Plane does not light particles with lamps).
    for (int i = 0; i < mainUsed_; ++i) updateMain(main_[i], mainUsed_, f, p, u, amount / life, look);
    if (distantUsed_ > 0) {
        const Params d = distantParams(p);
        if (!agl_) agl_ = XPLMFindDataRef("sim/flightmodel/position/y_agl");
        // The camera's height above the ground, taking it as level from the aircraft.
        const double agl = std::max(0.0, (agl_ ? XPLMGetDataf(agl_) : 0.0f) + f.camera.y - f.acfPos.y);
        // Drawn big to show at all, these flakes look closer than they are, and
        // at their true speed as if they hung in the air: they fall and drift
        // faster (same slant). The aircraft's own motion stays as it is.
        const double k2 = clampd(p.snow_distant_speed, 1, 5);
        const Vec3 own = scale(f.cameraVel, k);
        const Vec3 u2 = sub(scale(add(u, own), k2), own);
        for (int i = 0; i < distantUsed_; ++i) updateMain(distant_[i], distantUsed_, f, d, u2, amount / life, look, agl);
    }

    // --- Rain in the aircraft's light beams: glows by itself, as bright as
    // the light is on, fading with distance; hardly visible in daylight.
    // Each box lies along its beam (the object's -z), so the drops fill the
    // cone the lamp lights; they live briefly, so they don't fall far out of it.
    double glowPeak = 1e-6;
    double glowPeakTaxi = 1e-6;
    for (double d = 0; d <= std::max(p.beam_length_m, 1.0f); d += 1.0) {
        glowPeak = std::max(glowPeak, glow(d, p));
        glowPeakTaxi = std::max(glowPeakTaxi, glow(d, p, true));
    }
    const float beamLife = std::max(p.beam_life_s, 0.1f);
    const Fuselage fu = fuselageOf(f, p);
    const bool beamInside = f.insideView && len(sub(f.camera, f.acfPos)) < std::max(fu.front, fu.back) + 10;
    const Vec3 fwd = scale(f.acfBack, -1);
    const float power[FrameState::kNumBeams] = {p.landing_l_power, p.landing_r_power, p.taxi_power};
    for (size_t i = 0; i < segments_.size(); ++i) {
        const Segment& sg = segments_[i];
        const AcfBeam& D = beamDefs_[sg.beam];
        const Vec3 lamp = add(f.acfPos, add(scale(f.acfRight, D.pos.x), add(scale(f.acfUp, D.pos.y), scale(f.acfBack, D.pos.z))));
        Vec3 dir = add(scale(f.acfRight, D.dir.x), add(scale(f.acfUp, D.dir.y), scale(f.acfBack, D.dir.z)));
        dir = scale(dir, 1.0 / std::max(len(dir), 1e-6));
        float strength;
        double shift = 0;
        if (fallback_) {
            const int k = std::min(sg.beam, FrameState::kNumBeams - 1);
            strength = (lightIsOn(sg.beam, f.beams[k].ratio) ? 1.0f : 0.0f) * std::sqrt(std::min(power[k] / 300000.0f, 1.0f));
            // The settings' lamps sit near the reference point: start the rain
            // at the nose, so it is over the lit ground rather than beside the fuselage.
            const double lampAhead = dot(sub(lamp, f.acfPos), fwd);
            shift = std::max(0.0, fu.front - lampAhead) / std::max(dot(dir, fwd), 0.5);
        } else {
            // Brighter lamps light the rain more: candela from the OBJ (airliner
            // landing lights ~765000), else a guess by kind. Fourth root and
            // at least 0.8: the square root left the 777's taxi (85000 cd,
            // 0.33) and turnoff lights (12000 cd, 0.15) all but invisible.
            // Taxi and turnoff lights are dimmed by drop count instead (see start()).
            const float k = D.taxi ? 1.0f
                                   : D.cd > 0 ? static_cast<float>(clampd(std::pow(D.cd / 765000.0, 0.25), 0.8, 1.0))
                                              : 1.0f;
            const float r = AircraftLights::ratio(D);
            strength = (lightIsOn(sg.beam, r) ? 1.0f : 0.0f) * k;
            // Diagnostics: each lamp's switch datarefs as they change.
            const size_t b = static_cast<size_t>(sg.beam);
            if (lampState_.size() != beamDefs_.size()) {
                lampState_.assign(beamDefs_.size(), std::string());
                lampLogs_.assign(beamDefs_.size(), 0);
            }
            if (b < lampState_.size() && lampLogs_[b] < 60) {
                const std::string st = AircraftLights::state(D);
                if (st != lampState_[b]) {
                    lampState_[b] = st;
                    ++lampLogs_[b];
                    xppLog("Beam rain: beam %d switches: %s, ratio %.2f -> %s", sg.beam, st.c_str(), r,
                           strength > 0 ? "on" : "off");
                }
            }
        }
        strength *= 1.0f - 0.85f * f.daylight;
        const Vec3 centre = add(add(lamp, scale(dir, sg.d + shift)), Vec3{0, sg.lift, 0});

        // Like every rain box, its z runs the way the drops move (boxes along
        // the light crashed X-Plane, v0.5.0-0.5.2); rolled so x runs along the beam.
        // beam_upright = 1: the box stands straight up (z down) instead of
        // leaning with the wind-blown drops, whose slant made each box a
        // tilted slab and the beam's top a sawtooth; the drops still fall slanted.
        // In cockpit and cabin views the box leans with the drops' motion
        // past you, like the main rain, so a hole along z can keep them out
        // of the fuselage (at speed they came in through the windscreen).
        const Vec3 down = add(f.cameraVel, Vec3{0, -1, 0});
        const BoxFrame bf = boxFrame(f, p.beam_upright != 0 && !beamInside ? down : u, true, &dir);

        // On or off at once, like the lamp: no fading with the light's
        // brightness, and switching off removes the drops already falling.
        show(beams_[i], strength > 0);
        if (beamOn_.size() != beamDefs_.size()) beamOn_.assign(beamDefs_.size(), -1);
        if (beamOn_[sg.beam] != (strength > 0)) {
            beamOn_[sg.beam] = strength > 0;
            xppLog("Beam rain: beam %d %s (%s)", sg.beam, strength > 0 ? "on" : "off",
                   fallback_ ? "light_* settings" : D.sources().c_str());
        }
        float* v = beams_[i].values.data();
        const double count = densityAt(sg) * segVolume(sg, p) * std::max(p.beam_density, 0.0f) * sg.thin;
        // Left and right halves each get half; no hole (w = 0, y0 = y1 = middle).
        double rate = 0.5 * beamAmount * count / beamLife; // per half of the box
        // Just switched on: the beam's full load of drops in the first two
        // frames, so it is full at once rather than filling over a drop's life.
        const size_t b = static_cast<size_t>(sg.beam);
        if (strength > 0.01f && b < onFrames_.size() && onFrames_[b] >= 1 && onFrames_[b] <= 2)
            rate = std::max(rate, std::min(0.25 * beamAmount * count / frameDt_, 90000.0));
        else if (strength > 0.01f && b < onFrames_.size() && onFrames_[b] > 2) {
            // Those first drops all die within (1 +- gLifeVar) lives: none
            // more until then, and as fast as they die while they do, so the
            // beam stays as full instead of nearly doubling (most visible with
            // slow, long-lived snowflakes).
            const double t = onFrames_[b] * frameDt_ / beamLife;
            if (t < 1 - gLifeVar) rate = 0;
            else if (t < 1 + gLifeVar) rate /= 2 * gLifeVar;
        }
        v[kNear] = strength > 0.01f ? static_cast<float>(rate) : 0.0f;
        v[kNear + 1] = v[kNear + 2] = 0;
        v[kNear + 3] = 0;
        v[kNear + 4] = v[kNear + 5] = 0.5f;
        // (The fuselage hole, in cockpit and cabin views, is set below, once
        // the box's place is known.)
        // Same fall as the main rain looks slower in the beams (longer streaks,
        // further away), so beam_speed_scale can speed it up.
        v[kSpeed] = speed * std::max(p.beam_speed_scale, 0.1f);
        // Dimmer right at the lamp, brightest some way out, fading far away;
        // scaled so the brightest point is full strength (beam_alpha).
        const double peak = D.taxi ? glowPeakTaxi : glowPeak;
        v[kAlpha] = static_cast<float>(strength * glow(sg.d, p, D.taxi) / peak * look);
        // Snowflakes far down a beam: each is a few millimetres, so with
        // distance it shrinks to less than a pixel and you stop seeing it.
        // They keep their true size and fade: half as bright at
        // beam_snow_fade_m, gone a few times further.
        if (snow_) {
            const double q = sg.d / std::max(p.beam_snow_fade_m, 1.0f);
            v[kAlpha] = static_cast<float>(v[kAlpha] / (1 + q * q));
        }
        setAim(v, bf, u);
        // A random shift every frame, as for the main rain (no lines of drops),
        // which also softens the edges between boxes.
        const Vec3 at = add(centre, add(scale(bf.X, jitter(0.4 * segHalf(sg, p, 0))),
                                        add(scale(bf.Y, jitter(0.4 * segHalf(sg, p, 1))),
                                            scale(bf.Z, jitter(0.4 * segHalf(sg, p, 2))))));
        if (beamInside && v[kNear] > 0) {
            // No drop starts where its path (along the box's z) would cross
            // the fuselage: a hole |x| < w, y0 < y < y1 around its outline;
            // the rest of the box keeps the same density. To spare: half a
            // metre plus what a drop can stray sideways on its way to the
            // fuselage (each leaves up to ~9 deg off the box's z; with only
            // half a metre a few still fell into the cockpit, v0.7.4).
            const double bx = segHalf(sg, p, 0), by = segHalf(sg, p, 1), bz = segHalf(sg, p, 2);
            const Outline o0 = outline(f, fu, bf, at);
            double zmin = 1e9;
            for (int c = 0; c < 8; ++c) {
                const Vec3 corner = add(f.acfPos, add(scale(f.acfRight, (c & 1) ? fu.hw : -fu.hw),
                                                      add(scale(f.acfUp, (c & 2) ? fu.hh : -fu.hh),
                                                          scale(f.acfBack, (c & 4) ? fu.back : -fu.front))));
                zmin = std::min(zmin, dot(sub(corner, at), bf.Z));
            }
            // Drops move along -z: from the box's far side down to the fuselage.
            const double fallTo = std::max(0.0, bz - zmin);
            const double m = std::min(0.5 + std::tan((gSpreadDeg + 2) / kRadToDeg) * fallTo, 8.0);
            Outline o = o0;
            o.xmin -= m;
            o.xmax += m;
            o.ymin -= m;
            o.ymax += m;
            if (o.xmax > -bx && o.xmin < bx && o.ymax > -by && o.ymin < by) {
                const double w = clampd(std::max(std::fabs(o.xmin), std::fabs(o.xmax)), 0, bx);
                const double y0 = clampd(o.ymin, -by, by), y1 = clampd(o.ymax, y0, by);
                const double rho = 2.0 * v[kNear] / (4.0 * bx * by); // per unit of the box's x-y area
                v[kNear] = static_cast<float>(rho * (bx - w) * 2 * by);
                v[kNear + 1] = static_cast<float>(rho * 2 * w * (y0 + by));
                v[kNear + 2] = static_cast<float>(rho * 2 * w * (by - y1));
                v[kNear + 3] = static_cast<float>(w / bx);
                v[kNear + 4] = static_cast<float>((y0 + by) / (2 * by));
                v[kNear + 5] = static_cast<float>((y1 + by) / (2 * by));
            }
        }
        place(beams_[i], at, bf.psi, bf.theta, bf.phi);
    }

    updateDrips(f, p, k, windK, main_[0].values[kAlpha]);
    updateDrift(f, pIn, k);

    const int state = precip > 0 ? 1 : 0;
    if (state != lastState_) {
        lastState_ = state;
        const float* v = main_[0].values.data();
        xppLog("Particle rain: %s (near rate %.0f/s, speed %.1f m/s, precipitation %.2f, opacity x%.2f)",
               state ? "emitting" : "idle", 2 * v[kNear] + v[kNear + 1] + v[kNear + 2], speed, f.precip,
               v[kAlpha]);
    }
}

// Water dripping off the aircraft. The airframe gets wet in rain (fully in
// drip_wet_s) and dries over about drip_dry_s after it; while wet, each edge
// sheds drops in proportion to the surface draining to it. Parked and
// taxiing only: faster, the airflow blows the water away.
void ParticleRain::updateDrips(const FrameState& f, const Params& p, double k, double windK, float alpha)
{
    // Wetness: up toward how hard it rains, down as the aircraft dries.
    const double rain = p.enabled != 0 ? f.precip * (1.0 - f.snowMix) : 0.0;
    const double target = clampd(2.0 * rain, 0, 1); // moderate rain already wets it through
    if (target > wetness_)
        wetness_ = std::min(target, wetness_ + frameDt_ / std::max(p.drip_wet_s, 1.0f));
    else
        wetness_ = target + (wetness_ - target) * std::exp(-frameDt_ * 3.0 / std::max(p.drip_dry_s, 1.0f));
    {
        static int loggedQuarter = -1;
        const int q = static_cast<int>(wetness_ * 4 + 0.5);
        if (q != loggedQuarter) {
            loggedQuarter = q;
            xppLog("Aircraft wetness %.2f (%s)", wetness_, dripEdges_.empty() ? "no dripping water loaded" : "drips scale with it");
        }
    }
    if (dripEdges_.empty()) return;

    const double speed = len(f.cameraVel);
    const double vmax = std::max(p.drip_max_speed_mps, 1.0f);
    const double t = clampd((speed - 0.4 * vmax) / (0.6 * vmax), 0, 1);
    const double speedK = 1 - t * t * (3 - 2 * t);
    const double fall = std::max(p.drip_fall_mps, 0.5f);
    // Like the rain: falling, drifting with the wind, and (for the streaks'
    // look) a share of the aircraft's reverse motion.
    const Vec3 u = {windK * f.wind.x - k * f.cameraVel.x, windK * f.wind.y - fall - k * f.cameraVel.y,
                    windK * f.wind.z - k * f.cameraVel.z};
    for (size_t i = 0; i < dripEdges_.size(); ++i) {
        System& s = drips_[i];
        if (!s.inst) continue;
        const DripEdge& e = dripEdges_[i];
        auto world = [&](const Vec3& b) {
            return add(f.acfPos, add(scale(f.acfRight, b.x), add(scale(f.acfUp, b.y), scale(f.acfBack, b.z))));
        };
        const Vec3 A = world(e.a), B = world(e.b);
        Vec3 along = sub(B, A);
        if (len(along) < 1e-3) along = f.acfRight;
        along = scale(along, 1.0 / len(along));
        const BoxFrame bf = boxFrame(f, u, true, &along);
        // The box's -z is the drops' path past the aircraft: start them at
        // the edge, not a box-half above it.
        const Vec3 at = add(scale(add(A, B), 0.5), scale(bf.Z, -kDripThick));
        float* v = s.values.data();
        const double rate = std::max(p.drip_rate, 0.0f) * e.area * wetness_ * speedK;
        v[kNear] = static_cast<float>(0.5 * rate); // each half of the box
        v[kNear + 1] = v[kNear + 2] = v[kNear + 3] = 0;
        v[kNear + 4] = v[kNear + 5] = 0.5f;
        v[kSpeed] = static_cast<float>(len(u));
        v[kAlpha] = alpha;
        setAim(v, bf, u);
        place(s, at, bf.psi, bf.theta, bf.phi);
    }
}

// Snow drifting over the ground: wind lifts the loose snow lying there
// (X-Plane's own snow cover) and carries it low along the surface, also
// across cleared runways. Needs wind, dry snow (cold) and the camera near the
// ground. The layer is as high as the wind is strong (drift_height_m at its
// strongest).
void ParticleRain::updateDrift(const FrameState& f, const Params& p, double k)
{
    // Diagnostics: X-Plane's snow and runway values as they change.
    {
        const int rc = f.runwayCond < 0 ? -1 : static_cast<int>(std::lround(f.runwayCond));
        const int sn = f.groundSnow < 0 ? -1 : static_cast<int>(std::lround(f.groundSnow * 20));
        if (rc != loggedRunway_ || sn != loggedSnow_) {
            loggedRunway_ = rc;
            loggedSnow_ = sn;
            xppLog("X-Plane ground snow (wxr/snow_now) %.2f, runway condition %d (0 dry, 1-3 wet, 4-6 puddles, 7+ "
                   "snow or ice; -1 = not found)",
                   f.groundSnow, rc);
        }
    }
    if (!drift_.inst) return;
    float* v = drift_.values.data();
    for (int i = 0; i < 10; ++i) v[i] = 0;

    if (!probe_) probe_ = XPLMCreateProbe(xplm_ProbeY);
    XPLMProbeInfo_t info = {};
    info.structSize = sizeof(info);
    if (!probe_ || XPLMProbeTerrainXYZ(probe_, static_cast<float>(f.camera.x), static_cast<float>(f.camera.y),
                                       static_cast<float>(f.camera.z), &info) != xplm_ProbeHitTerrain)
        return;
    const double groundY = info.locationY;
    const double camH = f.camera.y - groundY;

    // How hard it drifts: snow to blow, wind to blow it, cold enough to be
    // loose (wet snow near 0 C sticks), and the camera low enough to see it.
    const double cover = std::max(f.groundSnow > 0 ? f.groundSnow / std::max(p.drift_full_snow, 0.01f) : 0.0,
                                  static_cast<double>(f.precip * f.snowMix));
    const double wind = std::hypot(f.wind.x, f.wind.z);
    const double w0 = p.drift_wind_mps, w1 = std::max(p.drift_full_wind_mps, p.drift_wind_mps + 1.0f);
    const double tw = clampd((wind - w0) / (w1 - w0), 0, 1);
    const double windK = tw * tw * (3 - 2 * tw);
    const double cold = clampd((0.5 - f.dbgTempC) / 4.0, 0, 1);
    const double low = clampd((40.0 - camH) / 25.0, 0, 1);
    const double amount = p.enabled != 0 ? clampd(cover, 0, 1) * windK * cold * low : 0.0;
    {
        const int q = static_cast<int>(amount * 4 + 0.5);
        if (q != loggedDrift_) {
            loggedDrift_ = q;
            xppLog("Drifting snow %.2f (snow cover %.2f, wind %.1f m/s, %.1f C, camera %.0f m above the ground)", amount,
                   cover, wind, f.dbgTempC, camH);
        }
    }
    if (amount <= 0.001 || wind < 0.1) return;

    // Along the wind, settling a little (0.1 m/s: more tilts the long, flat
    // layer into the ground at one end); plus, like the rain, a share of the
    // aircraft's reverse motion for the streaks' look.
    const double speed = wind * std::max(p.drift_speed_scale, 0.05f);
    const Vec3 u = {f.wind.x / wind * speed - k * f.cameraVel.x, -0.1 - k * f.cameraVel.y,
                    f.wind.z / wind * speed - k * f.cameraVel.z};
    const Vec3 up = {0, 1, 0};
    const BoxFrame bf = boxFrame(f, u, false, &up);

    // The layer's top: higher in stronger wind; from the cockpit of a low
    // aircraft, kept a metre under the eyes.
    const double half = 0.5 * std::max(p.drift_height_m, 0.2f);
    double h = 2 * half * (0.35 + 0.65 * windK);
    if (f.insideView) h = std::min(h, std::max(0.2, camH - 1.0));
    const double box = std::max(p.drift_box_m, 5.0f);
    const double life = std::max(p.drift_life_s, 0.2f);
    // Centred on the camera over the ground, moved upstream by half of how
    // far the snow travels, so it streams past you; a random shift every
    // frame (no lines of particles).
    const Vec3 rel = sub(u, f.cameraVel);
    const double up0 = clampd(0.5 * len(rel) * life, 0, 0.6 * box);
    Vec3 at = {f.camera.x, groundY + half * std::max(bf.Y.y, 0.2), f.camera.z};
    at = add(at, add(scale(bf.Z, up0 + jitter(0.15 * box)), scale(bf.X, jitter(0.15 * box))));

    const double count = std::max(p.drift_count, 0.0f) * amount;
    // The "below" emitter alone, across the whole box (w = 1), from the
    // bottom of the box up to h.
    v[kNear + 1] = static_cast<float>(count / life);
    v[kNear + 3] = 1.0f;
    v[kNear + 4] = static_cast<float>(clampd(h / (2 * half), 0.05, 1));
    v[kNear + 5] = 1.0f;
    v[kSpeed] = static_cast<float>(len(u));
    const float night = static_cast<float>(clampd(p.snow_night_visibility, 0, 1));
    v[kAlpha] = night + (1.0f - night) * f.daylight;
    setAim(v, bf, u);
    place(drift_, at, bf.psi, bf.theta, bf.phi);
}

// How much snow lies on the aircraft (0..1): it builds up in falling snow
// below freezing (fully in shell_build_s of heavy snow), melts above 1 C,
// and blows off at speed. Loaded parked in snow below freezing, it starts
// snowed on (as much as the ground is).
void ParticleRain::updateShell(const FrameState& f, const Params& p)
{
    const double speed = len(f.cameraVel);
    const double t = f.dbgTempC;
    // Loaded once it is cold enough for snow (below 3 C) or for the test.
    if (!shellDir_.empty() && shellLoadedKey_ != acfLights_.shellKey() && (t < 3 || p.shell_force >= 0))
        loadShell(shellDir_, p);
    if (!shellInit_) {
        shellInit_ = true;
        shellCover_ = 0;
        if (p.shell_start_covered != 0 && speed < 2 && t < 0.5 && f.groundSnow > 0)
            shellCover_ = 0.9 * clampd(f.groundSnow / std::max(p.drift_full_snow, 0.01f), 0, 1);
        xppLog("Snow on the aircraft at the start: %.2f (ground snow %.2f, %.1f C, %.1f m/s)", shellCover_,
               f.groundSnow, t, speed);
        for (double& a : wsAmount_) a = shellCover_; // the windshield as much
        wsHavePrev_ = false;
        for (bool& m : wsMoved_) m = false;
    }
    const double dt = frameDt_;
    const double snowing = p.enabled != 0 ? f.precip * f.snowMix : 0.0;
    if (t < 0.5) shellCover_ += snowing * dt / std::max(p.shell_build_s, 10.0f);
    if (t > 1.0) shellCover_ -= (t - 1.0) * dt / std::max(p.shell_melt_s, 10.0f);
    if (speed > p.shell_blow_mps) shellCover_ *= std::exp(-dt * (speed - p.shell_blow_mps) / 20.0);
    shellCover_ = clampd(shellCover_, 0, 1);
    const double shown = p.enabled == 0 ? 0.0 : p.shell_force >= 0 ? clampd(p.shell_force, 0, 1) : shellCover_;
    {
        const int q = static_cast<int>(std::lround(shown * 10));
        if (q != loggedCover_) {
            loggedCover_ = q;
            xppLog("Snow on the aircraft: %.1f%s", shown, p.shell_force >= 0 ? " (shell_force)" : "");
        }
    }
    shellRefs_.values[0] = static_cast<float>(shown);
    shellRefs_.values[1] = f.insideView ? 1.0f : 0.0f;
    if (shell_.empty()) return;
    updateWindshield(f, p);

    // The aircraft's orientation (inverse of rotate(): see place()).
    const Vec3 &X = f.acfRight, &Y = f.acfUp, &Z = f.acfBack;
    const double theta = -std::asin(clampd(Z.y, -1, 1)) * kRadToDeg;
    const double psi = std::atan2(-Z.x, Z.z) * kRadToDeg;
    const double phi = -std::atan2(X.y, Y.y) * kRadToDeg;
    for (size_t i = 0; i < shell_.size(); ++i) {
        System& s = shell_[i];
        s.values = shellRefs_.values;
        const Vec3& o = shellOffset_[i];
        const Vec3 at = add(f.acfPos, add(scale(X, o.x), add(scale(Y, o.y), scale(Z, o.z))));
        place(s, at, psi, theta, phi);
    }
}

// Snow on the windshield, per cell: like the rest of the aircraft but
// faster to build (ws_build_s), melted by window heat, and cleared wherever
// a wiper blade passed since the last frame.
void ParticleRain::updateWindshield(const FrameState& f, const Params& p)
{
    const std::vector<WiperDef>& ws = acfLights_.wipers();
    if (!shellInit_ || p.enabled == 0 || p.ws_snow == 0 || ws.empty()) {
        for (int c = 0; c < kWsCells; ++c) shellRefs_.values[static_cast<size_t>(2 + c)] = 0.0f;
        return;
    }
    const double dt = frameDt_;
    const double speed = len(f.cameraVel);
    const double t = f.dbgTempC;
    const double snowing = f.precip * f.snowMix;
    for (int c = 0; c < kWsCells; ++c) {
        double& a = wsAmount_[c];
        if (p.shell_force >= 0) {
            // The test: fills back in over about 10 s.
            a += (clampd(p.shell_force, 0, 1) - a) * std::min(1.0, dt / 10.0);
        } else {
            if (t < 0.5) a += snowing * dt / std::max(p.ws_build_s, 10.0f);
            if (t > 1.0) a -= (t - 1.0) * dt / std::max(p.shell_melt_s, 10.0f);
            if (f.windowHeat) a -= dt / std::max(p.ws_heat_s, 5.0f);
            if (speed > p.shell_blow_mps) a *= std::exp(-dt * (speed - p.shell_blow_mps) / 20.0);
        }
        a = clampd(a, 0, 1);
    }
    // The wipers: the strips each blade crossed since the last frame are clear.
    const int n = std::min(static_cast<int>(ws.size()), kMaxWipers);
    for (int w = 0; w < n; ++w) {
        const WiperDef& d = ws[static_cast<size_t>(w)];
        const double angle = AircraftLights::wiperAngle(d);
        if (wsHavePrev_ && std::fabs(angle - wsPrevA_[w]) > 0.01) {
            if (!wsMoved_[w]) {
                wsMoved_[w] = true;
                xppLog("Windshield snow: wiper %d moving (%.0f deg, %s)", w, angle, d.ref.c_str());
            }
            const double lo = std::min(angle, wsPrevA_[w]), hi = std::max(angle, wsPrevA_[w]);
            const double step = std::max(d.aMax - d.aMin, 1e-6) / kWiperStrips;
            for (int b = 0; b < kWiperStrips; ++b) {
                const double b0 = d.aMin + b * step, b1 = b0 + step;
                if (b1 >= lo && b0 <= hi) wsAmount_[w * kWsCellsPerWiper + b] = 0;
            }
        }
        wsPrevA_[w] = angle;
    }
    wsHavePrev_ = true;
    for (int c = 0; c < kWsCells; ++c) shellRefs_.values[static_cast<size_t>(2 + c)] = static_cast<float>(wsAmount_[c]);
}
