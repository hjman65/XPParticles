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

class AircraftLights {
public:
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
};
