#include "particle_rain.h"

#include "log.h"

#include "XPLMUtilities.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

const int kMaxParticles = 16000; // per particle type; X-Plane allows at most 16384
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

void registerSystem(ParticleRain::System& s, const std::string& prefix)
{
    const char* names[] = {"rate", "speed", "alpha"};
    for (int i = 0; i < 3; ++i) {
        s.refNames[i] = prefix + names[i];
        s.refs[i] = XPLMRegisterDataAccessor(s.refNames[i].c_str(), xplmType_Float, 0, nullptr, nullptr, getValue,
                                             nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                             nullptr, &s.values[i], nullptr);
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
    registerSystem(main_, "xpparticles/pss/");
    for (int i = 0; i < kMaxSegments; ++i) registerSystem(beams_[i], "xpparticles/beam/" + std::to_string(i) + "/");
}

void ParticleRain::unregisterDatarefs()
{
    unregisterSystem(main_);
    for (System& s : beams_) unregisterSystem(s);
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
    bool collide;    // die on hitting things (the aircraft), so rain stays outside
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
    s << "ALPHA_CURVE\nINTERP_MODE LINEAR\n\t0.000000\t0.000000\n\t0.150000\t" << L.alpha << "\n\t0.750000\t"
      << L.alpha << "\n\t1.000000\t0.000000\nEND_KEYFRAME_TABLE\n";
    s << curve("LENGTH_CURVE", L.length);
    s << " DIFFUSE " << L.lit << "\n AMBIENT " << L.lit << "\n";
    s << curve("EMISSIVE", L.emissive);
    s << "TINT\nINTERP_MODE LINEAR\n\t0.000000\t" << L.tint[0] << "\t" << L.tint[1] << "\t" << L.tint[2]
      << "\n\t1.000000\t" << L.tint[0] << "\t" << L.tint[1] << "\t" << L.tint[2] << "\nEND_KEYFRAME_TABLE\n";
    s << curve("GRAVITY_CURVE", 0) << curve("TURBULENCE", 0) << curve("DRAG_CURVE", 0) << curve("SPIN_CURVE", 0);
    s << curve("ELASTICITY", 1);
    s << " COLLISION_MODE " << (L.collide ? "DIE" : "NONE") << "\nEND_PARTICLE\n";
    return s.str();
}

// A box of half-size b around the emitter with an empty core of half-size c,
// split into slabs. Particles move along -z (the object faces the way the
// rain moves), so the slab upstream of the core (+z) is left out: nothing
// starts where it would then travel through the core, i.e. past the camera.
struct Slab {
    double x0, x1, y0, y1, z0, z1;
    double volume() const { return (x1 - x0) * (y1 - y0) * (z1 - z0); }
};

std::vector<Slab> hollowBox(double b, double c)
{
    c = std::min(std::max(c, 0.0), b * 0.9);
    if (c <= 0) return {{-b, b, -b, b, -b, b}};
    return {
        {c, b, -b, b, -b, b},   {-b, -c, -b, b, -b, b},  // right, left
        {-c, c, c, b, -b, b},   {-c, c, -b, -c, -b, b},  // top, bottom
        {-c, c, -c, c, -b, -c},                         // front (downstream)
    };
}

// Emitters for one layer, one per slab, each with a single sub-emitter (the
// layout X-Plane's own files use; several sub-emitters in one emitter crashed
// X-Plane 12.4). rateShare = this layer's share of the rate the system's rate
// dataref gives. Adds the matching EMITTER lines for the OBJ to objLines.
std::string emitters(const std::string& prefix, int type, double box, double core, double life, double rateShare,
                     const std::string refs[3], std::string& objLines)
{
    std::ostringstream s;
    s.setf(std::ios::fixed);
    s.precision(6);
    const std::vector<Slab> slabs = hollowBox(box, core);
    double total = 0;
    for (const Slab& sl : slabs) total += sl.volume();
    int i = 0;
    for (const Slab& sl : slabs) {
        const double share = rateShare * sl.volume() / total;
        const std::string name = prefix + "_" + std::to_string(i++);
        objLines += "EMITTER " + name + " 0 0 0 0 0 0\n";
        s << "EMITTER\n NAME " << name << "\n EMIT_MODE STREAM\n";
        s << "SUB_EMITTER\n PARTICLE_TYPE " << type << "\n";
        // Slot 1: particles per second (dataref), scaled to this slab.
        s << range("EMIT_RATE", 0, 0, 1, 200000, 200000 * share, 200000 * share);
        // Slot 2: speed (m/s); each drop 12% slower or faster.
        s << range("INITIAL_SPEED", 0, 0, 2, 200, 176, 224);
        s << range("ROTATION_SPEED", 1, 1);
        // Slightly different angles, so streaks aren't all parallel.
        s << range("INITIAL_HEADING", -4, 4) << range("INITIAL_PITCH", -4, 4);
        s << range("DX", sl.x0, sl.x1) << range("DY", sl.y0, sl.y1) << range("DZ", sl.z0, sl.z1);
        s << range("DLON", 0, 0) << range("DLAT", 0, 0) << range("INITIAL_ROTATION", 0, 0);
        s << range("INITIAL_SIZE", 0.6, 1.4);
        // Slot 3: opacity multiplier (dataref), with drop to drop variety.
        s << range("INITIAL_ALPHA", 0, 0, 3, 1, 0.35, 1.0);
        s << range("TIME_TO_LIVE", life * 0.8, life * 1.2);
        s << "END_SUB_EMITTER\n";
        s << "DATAREFS 4\nDREF \nDREF " << refs[0] << "\nDREF " << refs[1] << "\nDREF " << refs[2]
          << "\nEND_EMITTER\n";
    }
    return s.str();
}

int maxFor(double count) { return std::min(kMaxParticles, std::max(50, static_cast<int>(count * 1.25))); }

std::string pssHeader(const std::string& tex) { return "A\n1000\nPARTICLE_SYSTEM\n\n TEXTURE " + tex + "\n"; }
const char* kPssFooter = " TEX_CELLS_X 1\n TEX_CELLS_Y 1\nDATAREFS 0\nEND_PARTICLE_SYSTEM\n";

double clampd(double v, double lo, double hi) { return std::min(std::max(v, lo), hi); }

} // namespace

std::string ParticleRain::mainSystem(const std::string& tex, const Params& p, std::string& objLines)
{
    const std::string mode = billboardMode();
    const double life = std::max(p.particle_life_s, 0.1f);
    const double nearBox = std::max(p.particle_box_m, 1.0f);
    const double farBox = std::max(p.particle_far_box_m, static_cast<float>(nearBox) * 1.5f);
    const double nearCount = std::max(p.particle_count, 0.0f), farCount = std::max(p.particle_far_count, 0.0f);
    const double total = std::max(nearCount + farCount, 1.0);
    const double lit = clampd(p.particle_lit, 0, 1);
    // Rain is clear: greyish, and by default added as light rather than painted over the scene.
    const float tint = static_cast<float>(clampd(p.particle_tint, 0, 1));
    const bool additive = p.particle_additive != 0;
    const bool collide = p.particle_collision != 0;

    const Layer nearL = {"rain_near", maxFor(nearCount), p.particle_width_m, p.particle_length, p.particle_alpha,
                         lit, p.particle_emissive, {0.9f * tint, 0.95f * tint, tint}, additive, collide};
    const Layer farL = {"rain_far", maxFor(farCount), p.particle_far_width_m, p.particle_far_length,
                        p.particle_far_alpha, lit, p.particle_emissive, {0.9f * tint, 0.95f * tint, tint}, additive, collide};

    std::string s = pssHeader(tex) + particleBlock(nearL, mode) + particleBlock(farL, mode);
    s += emitters("rain_near", 0, nearBox, p.particle_core_m, life, nearCount / total, main_.refNames, objLines);
    // The far layer starts outside the near layer's box.
    s += emitters("rain_far", 1, farBox, nearBox, life, farCount / total, main_.refNames, objLines);
    return s + kPssFooter;
}

std::string ParticleRain::beamSystem(const std::string& tex, const Params& p, const Segment& seg,
                                     std::string& objLines)
{
    const bool additive = p.particle_additive != 0;
    const bool collide = p.particle_collision != 0;
    const std::string mode = billboardMode();
    const double life = std::max(p.particle_life_s, 0.1f);
    const double vol = std::pow(2.0 * seg.h, 3.0);
    const double count = mainDensity_ * vol * std::max(p.beam_density, 0.0f);
    // Lit only by the aircraft light: no sky light, glows by itself, light-coloured.
    const Layer L = {"beam", maxFor(count), p.particle_width_m, p.particle_length, p.beam_alpha, 0.0, 1.0,
                     {p.light_color_r, p.light_color_g, p.light_color_b}, additive, collide};
    const System& s = beams_[&seg - segments_.data()];
    return pssHeader(tex) + particleBlock(L, mode) + emitters("beam", 0, seg.h, 0, life, 1.0, s.refNames, objLines) +
           kPssFooter;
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
    s.obj = XPLMLoadObject(rel.c_str());
    if (!s.obj) {
        xppLog("X-Plane could not load %s; see the lines above from X-Plane for why", rel.c_str());
        return false;
    }
    const char* refs[] = {s.refNames[0].c_str(), s.refNames[1].c_str(), s.refNames[2].c_str(), nullptr};
    s.inst = XPLMCreateInstance(s.obj, refs);
    if (!s.inst) xppLog("X-Plane could not create an instance of %s", rel.c_str());
    return s.inst != nullptr;
}

void ParticleRain::unload(System& s)
{
    if (s.inst) XPLMDestroyInstance(s.inst);
    if (s.obj) XPLMUnloadObject(s.obj);
    s.inst = nullptr;
    s.obj = nullptr;
    for (float& v : s.values) v = 0;
}

void ParticleRain::start(const std::string& pluginDir, const Params& p, bool retry)
{
    stop();
    if (p.particle_rain == 0) {
        xppLog("Particle rain is off (particle_rain = 0)");
        return;
    }

    const char sep = pluginDir.find('\\') != std::string::npos ? '\\' : '/';
    const std::string dir = pluginDir + sep + "particles" + sep;
    std::error_code ec;
    fs::create_directories(fs::u8path(dir), ec);

    // Crash guard: this marker exists only while X-Plane loads and first runs
    // our particle files. If it is still there at start, that crashed the sim,
    // so don't try again unless the user asks.
    const fs::path marker = fs::u8path(dir + "loading.marker");
    if (fs::exists(marker, ec) && !retry) {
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
    if (!writeStreakTexture(dir + tex)) {
        xppLog("Could not write the particle texture to %s", dir.c_str());
        return;
    }

    // Near-layer density, which the beam rain matches.
    const double nearBox = std::max(p.particle_box_m, 1.0f), core = clampd(p.particle_core_m, 0, nearBox * 0.9);
    mainDensity_ = std::max(p.particle_count, 0.0f) / (std::pow(2 * nearBox, 3.0) - std::pow(2 * core, 3.0));

    // Beam segments: cubes along each light's beam, each as wide as the beam
    // there, out to beam_length_m, starting beam_start_m from the light.
    segments_.clear();
    if (p.beam_rain != 0) {
        const float outer[FrameState::kNumBeams] = {p.landing_l_outer_deg, p.landing_r_outer_deg, p.taxi_outer_deg};
        const float power[FrameState::kNumBeams] = {p.landing_l_power, p.landing_r_power, p.taxi_power};
        for (int b = 0; b < FrameState::kNumBeams; ++b) {
            if (power[b] <= 0) continue;
            const double t = std::tan(clampd(outer[b], 2, 40) * 3.14159265358979 / 180.0);
            // Start a few metres out: drops glowing right at the lamp sit in front of
            // the cockpit and flash in the pilot's face.
            double d = std::max(p.beam_start_m, 0.5f);
            for (int n = 0; n < 8 && d < p.beam_length_m && static_cast<int>(segments_.size()) < kMaxSegments; ++n) {
                const double h = std::max(0.4, d * t / (1.0 - t));
                segments_.push_back({b, d + h, h});
                d += 2 * h;
            }
        }
    }

    { std::ofstream(marker) << "XPParticles was loading " << dir << gen << "\n"; }
    marker_ = marker.u8string();
    framesSinceLoad_ = 0;

    std::string objLines;
    const std::string mainPss = mainSystem(tex, p, objLines);
    if (!load(main_, dir, gen + "_main", mainPss, objLines)) return;
    int beamsLoaded = 0;
    for (size_t i = 0; i < segments_.size(); ++i) {
        std::string lines;
        const std::string pss = beamSystem(tex, p, segments_[i], lines);
        if (load(beams_[i], dir, gen + "_beam" + std::to_string(i), pss, lines)) ++beamsLoaded;
    }
    xppLog("Particle rain loaded (%s), plus %d of %d light beam segments", gen.c_str(), beamsLoaded,
           static_cast<int>(segments_.size()));
    lastState_ = -1;
}

void ParticleRain::stop()
{
    // A normal stop is not a crash.
    if (!marker_.empty()) {
        std::error_code ec;
        fs::remove(fs::u8path(marker_), ec);
        marker_.clear();
    }
    unload(main_);
    for (System& s : beams_) unload(s);
}

// Positions a system's instance at pos, with its forward axis (-z, which the
// emitters fire along) pointing along u, and hands it its dataref values.
void ParticleRain::place(System& s, const Vec3& pos, const Vec3& u)
{
    if (!s.inst) return;
    XPLMDrawInfo_t di = {};
    di.structSize = sizeof(di);
    const double h = std::sqrt(u.x * u.x + u.z * u.z);
    if (h + std::fabs(u.y) > 1e-3) {
        di.heading = static_cast<float>(std::atan2(u.x, -u.z) * kRadToDeg);
        di.pitch = static_cast<float>(std::atan2(u.y, h) * kRadToDeg);
    }
    di.x = static_cast<float>(pos.x);
    di.y = static_cast<float>(pos.y);
    di.z = static_cast<float>(pos.z);
    XPLMInstanceSetPosition(s.inst, &di, s.values);
}

void ParticleRain::update(const FrameState& f, const Params& p)
{
    if (!main_.inst) return;
    float& rate = main_.values[0];
    // Running fine for a while (including emitting, if it rains): not a crash.
    if (!marker_.empty() && ++framesSinceLoad_ > 600 && rate > 0) {
        std::error_code ec;
        fs::remove(fs::u8path(marker_), ec);
        marker_.clear();
    }

    const float life = std::max(p.particle_life_s, 0.1f);
    const float precip = p.enabled != 0 ? f.precip : 0.0f;
    const float count = std::min(std::max(p.particle_count, 0.0f), static_cast<float>(kMaxParticles)) +
                        std::min(std::max(p.particle_far_count, 0.0f), static_cast<float>(kMaxParticles));

    // Particle velocity in the world: falling and drifting with the wind,
    // plus a share of the camera's reverse velocity so that streaks line up
    // with the flight path (radiating from ahead) rather than vertical.
    const double k = std::max(p.streak_align, 0.0f);
    const Vec3 u = {f.wind.x - k * f.cameraVel.x, f.wind.y - f.fallSpeed - k * f.cameraVel.y,
                    f.wind.z - k * f.cameraVel.z};
    const float speed = static_cast<float>(std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z));

    // --- Main rain: lit by the sky; at night only particle_night_visibility
    // of it shows (X-Plane does not light particles with lamps).
    const float night = std::min(std::max(p.particle_night_visibility, 0.0f), 1.0f);
    rate = precip * count / life;
    main_.values[1] = speed;
    main_.values[2] = night + (1.0f - night) * f.daylight;
    // Centre the spawn box a little ahead of the camera, where rain will be.
    const double v = std::sqrt(f.cameraVel.x * f.cameraVel.x + f.cameraVel.y * f.cameraVel.y +
                               f.cameraVel.z * f.cameraVel.z);
    const double ahead = v > 1.0 ? 0.6 * std::max(p.particle_box_m, 1.0f) / v : 0.0;
    place(main_, {f.camera.x + f.cameraVel.x * ahead, f.camera.y + f.cameraVel.y * ahead,
                  f.camera.z + f.cameraVel.z * ahead},
          u);

    // --- Rain in the aircraft's light beams: glows by itself, as bright as
    // the light is on, fading with distance; hardly visible in daylight.
    const float power[FrameState::kNumBeams] = {p.landing_l_power, p.landing_r_power, p.taxi_power};
    const double falloff = std::max(p.beam_falloff_m, 1.0f);
    for (size_t i = 0; i < segments_.size(); ++i) {
        const Segment& sg = segments_[i];
        const FrameState::Beam& B = f.beams[sg.beam];
        const float strength = B.ratio * std::sqrt(std::min(power[sg.beam] / 300000.0f, 1.0f)) *
                               (1.0f - 0.85f * f.daylight);
        System& s = beams_[i];
        const double vol = std::pow(2.0 * sg.h, 3.0);
        s.values[0] = strength > 0.01f
                          ? static_cast<float>(precip * mainDensity_ * vol * std::max(p.beam_density, 0.0f) / life)
                          : 0.0f;
        s.values[1] = speed;
        s.values[2] = static_cast<float>(strength / (1.0 + (sg.d / falloff) * (sg.d / falloff)));
        place(s, {B.pos.x + B.dir.x * sg.d, B.pos.y + B.dir.y * sg.d, B.pos.z + B.dir.z * sg.d}, u);
    }

    const int state = rate > 0 ? 1 : 0;
    if (state != lastState_) {
        lastState_ = state;
        xppLog("Particle rain: %s (rate %.0f/s, speed %.1f m/s, precipitation %.2f, opacity x%.2f)",
               state ? "emitting" : "idle", rate, speed, f.precip, main_.values[2]);
    }
}
