// The user's aircraft's own landing and taxi lights, read from its files.
//
// X-Plane aircraft define their lights in the OBJs listed in the .acf, as
// LIGHT_PARAM <name> x y z <params> (parameter names come from X-Plane's
// light definition files, LIGHT_PARAM_DEF) or LIGHT_SPILL_CUSTOM. Spill
// lights carry where they point (DX DY DZ) and how wide the beam is, so beam
// rain can fill the cones the aircraft really lights.
#pragma once

#include "sim_state.h"

#include "XPLMDataAccess.h"

#include <string>
#include <vector>

struct AcfBeam {
    Vec3 pos;           // aircraft frame relative to the CG: x right, y up, z aft (m)
    Vec3 dir;           // unit vector, same frame
    double halfDeg = 10; // half-angle of the cone
    bool taxi = false;   // taxi or turnoff light (dimmer than landing lights)
    // Brightness sources: the beam is as bright as the brightest.
    struct Ratio {
        XPLMDataRef ref = nullptr;
        int index = -1; // -1 = not an array
        std::string name; // for the log
        bool same(const Ratio& o) const { return ref == o.ref && index == o.index; }
    };
    std::vector<Ratio> ratios;
    // The OBJ's ANIM_show / ANIM_hide around the lamp, in order: add-ons
    // switch each lamp with their own datarefs this way.
    struct Cond {
        XPLMDataRef ref = nullptr;
        int index = -1;
        double lo = 0, hi = 0;
        bool show = true;
        std::string name; // for the log
    };
    std::vector<Cond> conds;
    std::string condText; // for the log, and lamps merge only with the same
    bool switched = false; // a condition is the lamp's own switch: on whenever shown
    int lights = 1; // how many of the aircraft's lights this beam stands for
    double cd = 0;  // the lamp's intensity in candela, if the OBJ gives it (0 = unknown)
    std::string sources() const; // the brightness datarefs, for the log
};

// An edge water drips from in rain (a trailing edge, or a stretch of the
// belly), found from the aircraft's own 3D model: a line from a to b in the
// aircraft frame relative to the CG (x right, y up, z aft, m).
struct DripEdge {
    Vec3 a, b;
    double area = 0;   // surface draining to it (m^2): how much water it sheds
    bool belly = false;
};

// A windshield wiper, from the aircraft's OBJ animation (an ANIM_rotate on
// a dataref named like "wiper"): it clears the snow on the glass it sweeps.
// Aircraft frame relative to the CG (x right, y up, z aft, m).
struct WiperDef {
    Vec3 pivot, axis;      // the blade turns about axis through pivot
    Vec3 e1;               // unit: from the pivot toward the blade tip, at angle a0
    double tip = 0, inner = 0; // the blade's reach from the pivot (m)
    double a0 = 0;         // the animation's angle when read (deg)
    int sign = 1;          // +1: the angle grows toward axis x e1
    double aMin = 0, aMax = 0; // the animation's angles at its ends (deg)
    std::string ref;       // its dataref (may have [index])
    std::vector<std::pair<double, double>> keys; // dataref value -> angle (deg)
};

// The windshield snow: per wiper, 16 strips across its sweep, then one for
// the glass it doesn't reach.
const int kWiperStrips = 16;
const int kWsCellsPerWiper = kWiperStrips + 1;
const int kMaxWipers = 3;
const int kWsCells = kMaxWipers * kWsCellsPerWiper;

// The snow shell: a copy of the aircraft's upward-facing outer surfaces,
// lifted a little, written as one OBJ per aircraft object with the same
// animations (so it follows flaps, wing flex and the like).
struct ShellPart {
    std::string file; // OBJ file name, in the shell folder
    Vec3 offset;      // the object's origin relative to the CG (aircraft frame, m)
    long tris = 0;
};

struct ShellOptions {
    std::string dir;     // where the OBJs go ("" = no shell)
    std::string texture; // the texture file name they use (in dir)
    double thick = 0.02; // lifted this far off the surface (m)
    double minUp = 0.45; // faces at least this upward (normal's up component)
    long maxTris = 400000;
};

class AircraftLights {
public:
    // Set before scan(): also build (or find, if already built) the snow
    // shell. The parts are kept until the next scan.
    void setShell(const ShellOptions& o) { shellOpt_ = o; }
    const std::vector<ShellPart>& shellParts() const { return shellParts_; }
    const std::string& shellKey() const { return shellKey_; } // changes with the aircraft and the options
    // The windshield wipers found (at most kMaxWipers), and a wiper's angle now (deg).
    const std::vector<WiperDef>& wipers() const { return wipers_; }
    static double wiperAngle(const WiperDef& w);

    // From the last scan: where water drips off the aircraft, strongest
    // first, and the height of the model's lowest point (its wheels: the
    // ground, when parked) relative to the CG (m).
    const std::vector<DripEdge>& drips() const { return drips_; }
    double groundY() const { return groundY_; }

    // Reads the user's aircraft's files if it changed since the last scan.
    // Returns the beams (empty if none were found).
    const std::vector<AcfBeam>& scan(int maxBeams, bool force);
    // Logs light switches and brightnesses turning on or off (diagnostics).
    static void watch();
    static float ratio(const AcfBeam& b); // 0 while the OBJ hides the lamp
    // The lamp's show/hide datarefs now, e.g. "1-sim/anim/lightTaxiL = 1.0
    // (shown)", rounded so it changes only when a switch moves (diagnostics).
    static std::string state(const AcfBeam& b);

private:
    std::string scannedPath_;
    int scannedMax_ = 0;
    std::vector<AcfBeam> beams_;
    std::vector<DripEdge> drips_;
    double groundY_ = -2;
    ShellOptions shellOpt_;
    std::vector<ShellPart> shellParts_;
    std::string shellKey_, scannedShellKey_;
    std::vector<WiperDef> wipers_;
};
