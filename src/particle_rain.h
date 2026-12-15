// Rain drawn by X-Plane's own particle system (X-Plane 12 never calls the
// plugin 3D drawing phase the GL renderer uses).
//
// The plugin writes a texture, particle systems (.pss) and OBJs with EMITTERs
// into plugins/XPParticles/particles/, loads them as instances and moves them
// every frame. Each emitter's rate, particle speed and opacity are keyframed
// on plugin datarefs, so the plugin controls how much rain falls, which way
// the streaks point and how visible they are.
//
// X-Plane lights particles only with the sun and sky, not with lamps. So:
// - the main system: rain around the camera, lit by the sky, faint at night;
// - beam systems: extra rain inside each aircraft light's cone (read from the
//   aircraft's own light definitions) that glows by itself in proportion to
//   that light, so at night rain shows where your lights shine.
#pragma once

#include "aircraft_lights.h"
#include "settings.h"
#include "sim_state.h"

#include "XPLMDataAccess.h"
#include "XPLMInstance.h"
#include "XPLMScenery.h"

#include <string>
#include <vector>

class ParticleRain {
public:
    // Before any object is loaded (X-Plane requires custom datarefs used by
    // an OBJ to exist first).
    void registerDatarefs();
    void unregisterDatarefs();

    // Writes the files from the settings and loads them. Safe to call again
    // to apply new settings. retry = the user asked (Reload settings): load
    // even if the last load crashed X-Plane.
    void start(const std::string& pluginDir, const Params& p, bool retry);
    // keepShell: leave the snow on the aircraft loaded (a restart for rain/snow).
    void stop(bool keepShell = false);

    // Every frame from a flight loop (never from a draw callback).
    void update(const FrameState& f, const Params& p);
    // The precipitation turned from rain to snow or back: call start() again.
    bool restartWanted() const { return restartWanted_; }
    // One line on what falls now, for the menu.
    const std::string& status() const { return status_; }

    // One loaded particle system: its object, instance and the values its
    // emitters read (plugin datarefs, handed to the instance every frame).
    struct System {
        std::vector<std::string> refNames;
        std::vector<XPLMDataRef> refs;
        std::vector<float> values;
        XPLMObjectRef obj = nullptr;
        XPLMInstanceRef inst = nullptr;
        int space = 0; // the instance's coordinate space (0 = world, as created)
        int forceSpace = -1; // always this space when X-Plane can (-1 = as attach_to_aircraft says)
    };

private:
    // A piece of a light beam covered by one beam system: a box along the
    // beam, h long each way and r wide each way, centred d metres from the
    // lamp, so stacked boxes follow the cone.
    struct Segment {
        int beam = 0;
        double d = 0, h = 0, r = 0;
        double thin = 1; // share of the full density, so big far boxes hold at most kBeamCap drops
        int index = 0;    // which box along its beam (0 = nearest the lamp)
        double vz = 0;    // vertical half size (r, or less where the aircraft blocks the light going up)
        double lift = 0;  // box centre this far above the beam's axis (m; negative = below)
        bool capped = false; // thinned by the per-box cap (not just by beam_taxi_brightness)
    };

    static void show(System& s, bool on);
    static double glow(double d, const Params& p, bool taxi = false);
    static double jitter(double a); // uniform in -a..a
    static double segHalf(const Segment& sg, const Params& p, int axis);
    static double segVolume(const Segment& sg, const Params& p);
    bool load(System& s, const std::string& dir, const std::string& base, const std::string& pss,
              const std::string& objLines);
    void unload(System& s);
    std::string billboardMode();
    std::string mainSystem(const std::string& tex, const Params& p, const System& sys, int share, std::string& objLines);
    std::string beamSystem(const std::string& tex, const Params& p, const Segment& seg, std::string& objLines);
    static void place(System& s, const Vec3& pos, const Vec3& u);
    static void place(System& s, const Vec3& pos, double psi, double theta, double phi);
    // share: how many systems the counts in p are split over; agl: the camera's height
    // above the ground for the distant snow, -1 for the main layers.
    void updateMain(System& s, int share, const FrameState& f, const Params& p, const Vec3& u, float rateScale, float look,
                    double agl = -1);

    static const int kMaxSegments = 64; // 40 until v0.6.8: with 8 lamps the beams ended ~78 m out
    // The main rain or snow. X-Plane allows ~16000 particles of a kind in one
    // system, so heavy precipitation is split evenly over several.
    static const int kMainSystems = 8;
    System main_[kMainSystems];
    int mainUsed_ = 1; // how many the settings need
    static int mainSystemsFor(const Params& p);
    // Snow beyond the main layers: the same kind of system, with a middle and
    // a far layer of bigger, sparser flakes that keep away from the camera.
    static const int kDistantSystems = 4;
    System distant_[kDistantSystems];
    int distantUsed_ = 0;
    static Params distantParams(const Params& p);
    XPLMDataRef agl_ = nullptr;
    std::string status_ = "Now: starting";
    System beams_[kMaxSegments];
    std::vector<Segment> segments_;

    // Water dripping off the aircraft: one system per edge (rain only).
    static const int kMaxDrips = 24;
    System drips_[kMaxDrips];
    std::vector<DripEdge> dripEdges_; // the loaded ones, in order
    std::vector<double> dripLife_;    // each one's drop life (s): long enough to reach the ground
    double wetness_ = 0;              // 0 dry .. 1 dripping fully; kept across restarts
    std::string dripSystem(const std::string& tex, const Params& p, size_t i, std::string& objLines);

    // Snow drifting over the ground in the wind (from X-Plane's snow cover).
    System drift_;
    XPLMProbeRef probe_ = nullptr; // finds the ground under the camera
    int loggedDrift_ = -1, loggedRunway_ = -99, loggedSnow_ = -99;
    std::string driftSystem(const std::string& tex, const Params& p, std::string& objLines);

    // Snow on the aircraft: the shell's parts (built from its 3D model),
    // shown as far as the snow has built up (coverage 0..1).
    System shellRefs_;                // owns the xpparticles/shell/* datarefs
    std::vector<System> shell_;       // one per part
    std::vector<Vec3> shellOffset_;   // each part's origin from the CG
    std::string shellLoadedKey_;
    std::string shellDir_; // where the shell is; "" = no snow on the aircraft
    double shellCover_ = 0;
    bool shellInit_ = false;
    int loggedCover_ = -1;
    // Snow on the windshield, per cell (see kWsCells), and where each wiper
    // was last frame (deg).
    double wsAmount_[kWsCells] = {};
    double wsPrevA_[kMaxWipers] = {};
    bool wsHavePrev_ = false;
    bool wsMoved_[kMaxWipers] = {}; // logged once each
    void updateWindshield(const FrameState& f, const Params& p);
    void loadShell(const std::string& dir, const Params& p);
    void unloadShell();
    void updateShell(const FrameState& f, const Params& p);
    void updateDrift(const FrameState& f, const Params& p, double k);
    void updateDrips(const FrameState& f, const Params& p, double k, double windK, float alpha);
    // The beams: the aircraft's own lights, or else the light_* settings
    // (then fallback_ is true and beam i is FrameState beam i).
    AircraftLights acfLights_;
    std::vector<AcfBeam> beamDefs_;
    bool fallback_ = false;
    std::vector<int> beamOn_; // last on/off state of each beam, for the log
    // Per beam: whether its light counts as on, its brightness last frame and
    // how many frames it has held steady (lights fade; the rain must not).
    std::vector<int> lightOn_, steady_;
    std::vector<float> lastRatio_;
    std::vector<long> lightFrame_;
    std::vector<int> onFrames_; // frames each beam's light has been on (0 = off)
    std::vector<std::string> lampState_; // each lamp's switch datarefs, last logged (diagnostics)
    std::vector<int> lampLogs_;          // how many times each lamp was logged
    double lastTime_ = -1, frameDt_ = 1.0 / 30;
    long frame_ = 0;
    bool lightIsOn(size_t beam, float ratio);
    double mainDensity_ = 0; // near-layer particles per m^3 in full rain
    double farDensity_ = 0;  // far-layer particles per m^3 in full rain
    double nearBox_ = 10;    // near layer's half-size (m)
    double densityAt(const Segment& sg) const;
    int lastInside_ = -1;

    std::string billboard_;
    bool billboardSearched_ = false;
    int lastState_ = -1;
    Params effective(const Params& in) const;
    bool snow_ = false;          // the loaded particles are snow (dots) rather than rain (streaks)
    float lastSnowMix_ = -1;     // the weather's rain/snow mix last frame (-1 = not yet known)
    int modeFrames_ = 0;         // frames the weather has disagreed with snow_
    bool restartWanted_ = false;
    int loggedBand_ = -1; // last rain intensity written to the log
    double loggedWind_ = -1, loggedWindFrom_ = 0; // last wind written to the log
    std::string marker_; // crash-guard file, removed once the rain has run a while
    int framesSinceLoad_ = 0;
    std::string markerPath_;  // where it goes; "" = nothing loaded
    int fallingFrames_ = 0;   // frames with rain or snow since loading
    bool blocked_ = false;    // the crash guard kept the particles from loading
};
