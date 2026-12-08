// Rain drawn by X-Plane's own particle system (X-Plane 12 never calls the
// plugin 3D drawing phase the GL renderer uses).
//
// At start the plugin writes a texture, a particle system (.pss) and an OBJ
// with one EMITTER into plugins/XPParticles/particles/, loads the OBJ as an
// instance and moves it with the camera every frame. The emitter's rate and
// particle speed are keyframed on two plugin datarefs, so the plugin controls
// how much rain falls and which way the streaks point.
#pragma once

#include "settings.h"
#include "sim_state.h"

#include "XPLMDataAccess.h"
#include "XPLMInstance.h"
#include "XPLMScenery.h"

#include <string>

class ParticleRain {
public:
    // Before any object is loaded (X-Plane requires custom datarefs used by
    // an OBJ to exist first).
    void registerDatarefs();
    void unregisterDatarefs();

    // Writes the files from the settings and loads them. Safe to call again
    // to apply new settings.
    // retry = the user asked (Reload settings): load even if the last load
    // crashed X-Plane.
    void start(const std::string& pluginDir, const Params& p, bool retry);
    void stop();

    // Every frame from a flight loop (never from a draw callback).
    void update(const FrameState& f, const Params& p);

private:
    bool writeFiles(const std::string& dir, const std::string& base, const Params& p);
    std::string billboardMode();

    XPLMObjectRef obj_ = nullptr;
    XPLMInstanceRef inst_ = nullptr;
    std::string files_[2]; // absolute paths of the .obj and .pss in use
    std::string billboard_;
    bool billboardSearched_ = false;

    XPLMDataRef rateRef_ = nullptr, speedRef_ = nullptr;
    int lastState_ = -1;
    std::string marker_;  // crash-guard file, removed once the rain has run a while
    int framesSinceLoad_ = 0;

public:
    // Values the emitter reads (also published as datarefs).
    float rate = 0;  // particles per second
    float speed = 0; // particle speed (m/s)
};
