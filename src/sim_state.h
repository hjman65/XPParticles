// Everything the renderer needs from the sim, gathered once per frame.
#pragma once

#include "settings.h"

#include "XPLMDataAccess.h"

#include <initializer_list>

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

// A dataref looked up by the first name that exists, read as a single number
// whatever its type (arrays read as their maximum element).
class DataRef {
public:
    bool find(std::initializer_list<const char*> names);
    bool valid() const { return ref_ != nullptr; }
    const char* name() const { return name_; }
    double get(double fallback = 0.0) const;
    void set(double v) const;
    int getFloats(float* out, int count) const; // for float-array datarefs
    int getInts(int* out, int count) const;     // for int-array datarefs

private:
    XPLMDataRef ref_ = nullptr;
    XPLMDataTypeID types_ = 0;
    const char* name_ = "";
};

struct SpotLight {
    Vec3 pos;           // OpenGL local coordinates (m)
    Vec3 dir;           // unit vector, local coordinates
    float cosInner = 1; // full brightness inside this
    float cosOuter = 1; // zero brightness outside this
    float power = 0;    // already multiplied by the switch/brightness ratio
};

struct FrameState {
    float precip = 0;  // 0..1 precipitation amount
    float snowFall = 1; // how fast snow this heavy falls (m/s)
    float snowMix = 0; // 0 = rain, 1 = snow
    float fallSpeed = 0;

    Vec3 wind;          // air-mass velocity, local coords (m/s)
    Vec3 camera;        // camera position, local coords (m)
    Vec3 look;          // unit vector the camera looks along, local coords
    Vec3 cameraVel;     // smoothed camera velocity, local coords (m/s)
    Vec3 windOffset;    // integrated wind drift (m), unbounded
    double fallOffset = 0; // integrated fall distance (m), unbounded
    float animTime = 0; // seconds, wraps; drives snow flutter

    float daylight = 0; // 0 night .. 1 full day
    float skyLux = 0;   // modelled sky illuminance under the current weather (lux)

    static const int kMaxLights = 4;
    SpotLight lights[kMaxLights];

    // The three configured lights (landing left, landing right, taxi), always
    // filled in, on or off: for the particle rain in the beams.
    struct Beam {
        Vec3 pos, dir;       // local coordinates
        float outerDeg = 10; // beam half-angle
        float ratio = 0;     // 0 = off .. 1 = full brightness
    };
    static const int kNumBeams = 3;
    Beam beams[kNumBeams];

    // The user's aircraft: reference point and body axes (local coordinates),
    // whether the view is inside it, and X-Plane's size figure for it.
    Vec3 acfPos, acfRight, acfUp, acfBack;
    bool insideView = false;
    float acfSizeZ = 0;
    float eyeZ = 0;        // default pilot eye position along the body, as X-Plane gives it (0 = unknown)
    int numLights = 0;

    // Debug values (exposed as read-only datarefs)
    float dbgLanding = 0, dbgTaxi = 0, dbgTempC = 0;
    float groundSnow = -1; // X-Plane's snow on the ground (-1 = unknown)
    float runwayCond = -1; // X-Plane's runway condition (-1 = unknown)
    bool windowHeat = false; // the windshield heat is on
};

class SimState {
public:
    void init();
    // Updates the frame state; cheap to call multiple times per frame (only
    // the first call in each sim cycle does work).
    const FrameState& update(const Params& p);
    const FrameState& frame() const { return f_; }

    // View datarefs, read inside the draw callback.
    DataRef modelview, projection, viewport, reverseZ;

private:
    FrameState f_;
    int lastCycle_ = -1;
    double lastTime_ = -1;
    Vec3 lastCam_;
    bool haveLastCam_ = false;

    DataRef precip_, rainPercent_, snowRatio_, regionRain_, temp_;
    float loggedPrecip_ = 0;
    int loggedSource_ = -1; // which X-Plane value last drove the precipitation (for the log)
    DataRef windX_, windY_, windZ_;
    DataRef planeX_, planeY_, planeZ_, planeVX_, planeVY_, planeVZ_;
    DataRef psi_, theta_, phi_;
    DataRef camX_, camY_, camZ_;
    DataRef sunPitch_, paused_;
    DataRef viewExternal_, acfSizeZ_, eyeZ_, viewHeading_, viewPitch_;
    DataRef groundSnow_, runwayCond_, windowHeat_;
    DataRef landingRatio_, landingSwitch_, taxiRatio_, taxiSwitch_;
};
