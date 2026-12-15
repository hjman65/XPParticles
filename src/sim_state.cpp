#include "sim_state.h"

#include "log.h"

#include "XPLMProcessing.h"

#include <algorithm>
#include <cmath>

namespace {

const double kDegToRad = 3.14159265358979323846 / 180.0;

float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

float smoothstep(float e0, float e1, float x)
{
    const float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

// Diffuse sky illuminance (lux) under cloud for a given sun elevation,
// interpolated in log space between typical measured values from deep night
// through twilight to an overcast day. Precipitation darkens it further.
float skyIlluminanceLux(float sunDeg, float precip)
{
    static const float table[][2] = {
        {-18.0f, 0.002f}, {-12.0f, 0.01f}, {-6.0f, 1.5f},   {-3.0f, 25.0f},     {0.0f, 200.0f},
        {5.0f, 1500.0f},  {10.0f, 3500.0f}, {20.0f, 8000.0f}, {40.0f, 15000.0f}, {90.0f, 22000.0f},
    };
    const int n = static_cast<int>(sizeof(table) / sizeof(table[0]));
    float lux = table[0][1];
    if (sunDeg >= table[n - 1][0]) {
        lux = table[n - 1][1];
    } else {
        for (int i = 0; i + 1 < n; ++i) {
            if (sunDeg < table[i + 1][0]) {
                if (sunDeg <= table[i][0]) break;
                const float t = (sunDeg - table[i][0]) / (table[i + 1][0] - table[i][0]);
                lux = std::exp(std::log(table[i][1]) + t * (std::log(table[i + 1][1]) - std::log(table[i][1])));
                break;
            }
        }
    }
    return lux * (1.0f - 0.5f * clamp01(precip));
}

Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 scale(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double length(const Vec3& a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }

// Aircraft -> OpenGL local rotation, the same convention X-Plane uses for
// drawing objects on the aircraft: Ry(-psi) * Rx(theta) * Rz(-phi).
struct AircraftRotation {
    double m[3][3];

    AircraftRotation(double psiDeg, double thetaDeg, double phiDeg)
    {
        const double h = -psiDeg * kDegToRad, p = thetaDeg * kDegToRad, r = -phiDeg * kDegToRad;
        const double ch = std::cos(h), sh = std::sin(h);
        const double cp = std::cos(p), sp = std::sin(p);
        const double cr = std::cos(r), sr = std::sin(r);
        double ry[3][3] = {{ch, 0, sh}, {0, 1, 0}, {-sh, 0, ch}};
        double rx[3][3] = {{1, 0, 0}, {0, cp, -sp}, {0, sp, cp}};
        double rz[3][3] = {{cr, -sr, 0}, {sr, cr, 0}, {0, 0, 1}};
        double t[3][3];
        mul(ry, rx, t);
        mul(t, rz, m);
    }

    static void mul(double a[3][3], double b[3][3], double out[3][3])
    {
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                out[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
    }

    Vec3 apply(const Vec3& v) const
    {
        return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
                m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
                m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
    }
};

} // namespace

// ---------------------------------------------------------------- DataRef

bool DataRef::find(std::initializer_list<const char*> names)
{
    for (const char* n : names) {
        XPLMDataRef r = XPLMFindDataRef(n);
        if (r) {
            ref_ = r;
            types_ = XPLMGetDataRefTypes(r);
            name_ = n;
            return true;
        }
    }
    return false;
}

double DataRef::get(double fallback) const
{
    if (!ref_) return fallback;
    if (types_ & xplmType_Double) return XPLMGetDatad(ref_);
    if (types_ & xplmType_Float) return XPLMGetDataf(ref_);
    if (types_ & xplmType_Int) return XPLMGetDatai(ref_);
    if (types_ & xplmType_FloatArray) {
        float v[16];
        const int n = XPLMGetDatavf(ref_, v, 0, 16);
        if (n <= 0) return fallback;
        return *std::max_element(v, v + n);
    }
    if (types_ & xplmType_IntArray) {
        int v[16];
        const int n = XPLMGetDatavi(ref_, v, 0, 16);
        if (n <= 0) return fallback;
        return *std::max_element(v, v + n);
    }
    return fallback;
}

void DataRef::set(double v) const
{
    if (!ref_) return;
    if (types_ & xplmType_Double) XPLMSetDatad(ref_, v);
    else if (types_ & xplmType_Float) XPLMSetDataf(ref_, static_cast<float>(v));
    else if (types_ & xplmType_Int) XPLMSetDatai(ref_, static_cast<int>(std::lround(v)));
}

int DataRef::getFloats(float* out, int count) const
{
    return ref_ ? XPLMGetDatavf(ref_, out, 0, count) : 0;
}

int DataRef::getInts(int* out, int count) const
{
    return ref_ ? XPLMGetDatavi(ref_, out, 0, count) : 0;
}

// --------------------------------------------------------------- SimState

void SimState::init()
{
    modelview.find({"sim/graphics/view/modelview_matrix"});
    projection.find({"sim/graphics/view/projection_matrix"});
    viewport.find({"sim/graphics/view/viewport"});
    reverseZ.find({"sim/graphics/view/is_reverse_float_z"});

    precip_.find({"sim/weather/aircraft/precipitation_on_aircraft_ratio",
                  "sim/weather/precipitation_on_aircraft_ratio"});
    // Old name, only if the new one is missing (X-Plane warns about using it).
    if (!precip_.valid()) rainPercent_.find({"sim/weather/rain_percent"});
    // Those are rain only; X-Plane reports falling snow separately.
    snowRatio_.find({"sim/weather/view/snow_ratio"});
    regionRain_.find({"sim/weather/region/rain_percent"});
    temp_.find({"sim/weather/aircraft/temperature_ambient_deg_c", "sim/weather/temperature_ambient_c",
                "sim/cockpit2/temperature/outside_air_temp_degc"});
    windX_.find({"sim/weather/aircraft/wind_now_x_msc", "sim/weather/wind_now_x_msc"});
    windY_.find({"sim/weather/aircraft/wind_now_y_msc", "sim/weather/wind_now_y_msc"});
    windZ_.find({"sim/weather/aircraft/wind_now_z_msc", "sim/weather/wind_now_z_msc"});

    planeX_.find({"sim/flightmodel/position/local_x"});
    planeY_.find({"sim/flightmodel/position/local_y"});
    planeZ_.find({"sim/flightmodel/position/local_z"});
    planeVX_.find({"sim/flightmodel/position/local_vx"});
    planeVY_.find({"sim/flightmodel/position/local_vy"});
    planeVZ_.find({"sim/flightmodel/position/local_vz"});
    psi_.find({"sim/flightmodel/position/psi"});
    theta_.find({"sim/flightmodel/position/theta"});
    phi_.find({"sim/flightmodel/position/phi"});

    camX_.find({"sim/graphics/view/view_x"});
    camY_.find({"sim/graphics/view/view_y"});
    camZ_.find({"sim/graphics/view/view_z"});
    sunPitch_.find({"sim/graphics/scenery/sun_pitch_degrees"});
    paused_.find({"sim/time/paused"});
    viewExternal_.find({"sim/graphics/view/view_is_external"});
    acfSizeZ_.find({"sim/aircraft/view/acf_size_z"});
    groundSnow_.find({"sim/private/controls/wxr/snow_now"});
    runwayCond_.find({"sim/weather/region/runway_friction", "sim/weather/runway_friction"});
    windowHeat_.find({"sim/cockpit2/ice/ice_window_heat_on", "sim/cockpit/switches/anti_ice_window_heat"});
    eyeZ_.find({"sim/aircraft/view/acf_peZ"});
    viewHeading_.find({"sim/graphics/view/view_heading"});
    viewPitch_.find({"sim/graphics/view/view_pitch"});

    landingRatio_.find({"sim/flightmodel2/lights/landing_lights_brightness_ratio"});
    landingSwitch_.find({"sim/cockpit2/switches/landing_lights_on", "sim/cockpit/electrical/landing_lights_on"});
    taxiRatio_.find({"sim/flightmodel2/lights/taxi_lights_brightness_ratio_auto",
                     "sim/flightmodel2/lights/taxi_lights_brightness_ratio"});
    taxiSwitch_.find({"sim/cockpit2/switches/taxi_light_on", "sim/cockpit/electrical/taxi_light_on"});

    const DataRef* report[] = {&modelview, &projection, &viewport, &reverseZ, &precip_, &rainPercent_, &snowRatio_,
                               &temp_, &windX_, &landingRatio_, &landingSwitch_, &taxiRatio_, &taxiSwitch_};
    for (const DataRef* d : report) {
        if (d->valid()) xppLog("Using dataref %s", d->name());
    }
    if (!precip_.valid() && !rainPercent_.valid()) xppLog("WARNING: no precipitation dataref found");
    if (!snowRatio_.valid()) xppLog("WARNING: no snowfall dataref found; snow may not show");
    if (!temp_.valid()) xppLog("WARNING: no temperature dataref found; assuming rain");
    if (!windX_.valid()) xppLog("WARNING: no wind dataref found; precipitation will not drift");
    if (!modelview.valid() || !projection.valid() || !viewport.valid())
        xppLog("WARNING: view matrix datarefs missing; nothing can be drawn");
}

const FrameState& SimState::update(const Params& p)
{
    const int cycle = XPLMGetCycleNumber();
    if (cycle == lastCycle_) return f_;
    lastCycle_ = cycle;

    const double now = XPLMGetElapsedTime();
    double dt = lastTime_ < 0 ? 0.0 : now - lastTime_;
    lastTime_ = now;
    dt = std::min(std::max(dt, 0.0), 0.25);
    const bool paused = paused_.get(0) != 0;
    const double simDt = paused ? 0.0 : dt;

    // --- Precipitation amount and type
    if (p.force_precip >= 0.0f) {
        f_.precip = clamp01(p.force_precip);
    } else {
        const float rain = clamp01(static_cast<float>(precip_.valid() ? precip_.get() : rainPercent_.get()));
        const float snow = clamp01(static_cast<float>(snowRatio_.get()));
        f_.precip = std::max(rain, snow);
        const int source = f_.precip <= 0.001f ? 0 : snow > rain ? 2 : 1;
        // Also as it gets stronger or weaker, with the weather's own setting,
        // to see whether X-Plane passes on how hard it rains or snows.
        if (source != loggedSource_ || std::fabs(f_.precip - loggedPrecip_) >= 0.1f) {
            loggedSource_ = source;
            loggedPrecip_ = f_.precip;
            xppLog("X-Plane's precipitation: %s (rain %.2f, snow %.2f, outside %.1f C; region rain_percent %.2f)",
                   source == 0 ? "none" : source == 1 ? "rain" : "snow", rain, snow, temp_.get(15.0),
                   regionRain_.get(-1));
        }
    }

    f_.dbgTempC = static_cast<float>(temp_.get(15.0));
    // Snow lying on the ground (X-Plane's own: 0 = none, ~0.25 = 1 cm .. 0.9 =
    // 25 cm, as xa-snow mapped it) and the runway condition (0 dry, 1-3 wet,
    // 4-6 puddles, 7+ snow or ice), or -1 if X-Plane has no such dataref.
    f_.groundSnow = groundSnow_.valid() ? static_cast<float>(groundSnow_.get()) : -1.0f;
    f_.runwayCond = runwayCond_.valid() ? static_cast<float>(runwayCond_.get()) : -1.0f;
    f_.windowHeat = windowHeat_.get() > 0.5;
    if (p.force_snow >= 0.0f) {
        f_.snowMix = clamp01(p.force_snow);
    } else {
        f_.snowMix = smoothstep(p.snow_temp_c + 1.5f, p.snow_temp_c - 1.5f, f_.dbgTempC);
    }

    // Light rain has smaller, slower drops: drizzle falls at rain_light_fall
    // of the heavy-rain speed (real drizzle ~2-3 m/s, heavy rain ~9).
    const float lightFall = clamp01(p.rain_light_fall);
    const float rainFall = p.rain_fall_mps * (lightFall + (1.0f - lightFall) * std::sqrt(f_.precip));
    // Snow hardly changes speed: heavy snow falls a little faster, as its
    // flakes clump into bigger ones (real flakes: about 1 to 1.5 m/s).
    const float lightSnow = clamp01(p.snow_light_fall);
    f_.snowFall = std::max(p.snow_fall_mps * (lightSnow + (1.0f - lightSnow) * f_.precip), 0.1f);
    f_.fallSpeed = rainFall + (f_.snowFall - rainFall) * f_.snowMix;

    // --- Air mass motion: precipitation drifts with the wind and falls.
    f_.wind = {windX_.get(), windY_.get(), windZ_.get()};
    f_.windOffset = add(f_.windOffset, scale(f_.wind, simDt));
    f_.fallOffset += f_.fallSpeed * simDt;
    f_.animTime = static_cast<float>(std::fmod(f_.animTime + simDt, 3600.0));

    // --- The viewer's velocity through the air: the aircraft's. (Until
    // v0.8.8 it was the camera's own motion, so moving the view around, which
    // moves the camera fast, swung all the rain and snow toward it as if
    // flying through it.) A view far from the aircraft (a tower view) stands
    // still.
    const Vec3 cam = {camX_.get(), camY_.get(), camZ_.get()};
    const Vec3 planeVel = {planeVX_.get(), planeVY_.get(), planeVZ_.get()};
    const Vec3 planeAt = {planeX_.get(), planeY_.get(), planeZ_.get()};
    if (paused || length(sub(cam, planeAt)) > 500.0) {
        f_.cameraVel = Vec3();
    } else {
        f_.cameraVel = planeVel;
    }
    f_.camera = cam;
    lastCam_ = cam;
    haveLastCam_ = true;

    // --- Daylight
    const float sun = static_cast<float>(sunPitch_.get(45.0));
    f_.daylight = smoothstep(-8.0f, 12.0f, sun);
    f_.skyLux = skyIlluminanceLux(sun, f_.precip);

    // --- Aircraft lights
    f_.dbgLanding = static_cast<float>(landingRatio_.valid() ? landingRatio_.get() : landingSwitch_.get());
    f_.dbgTaxi = static_cast<float>(taxiRatio_.valid() ? taxiRatio_.get() : taxiSwitch_.get());

    const AircraftRotation rot(psi_.get(), theta_.get(), phi_.get());
    const Vec3 planePos = {planeX_.get(), planeY_.get(), planeZ_.get()};
    f_.acfPos = planePos;
    f_.acfRight = rot.apply({1, 0, 0});
    f_.acfUp = rot.apply({0, 1, 0});
    f_.acfBack = rot.apply({0, 0, 1});
    f_.insideView = viewExternal_.valid() && viewExternal_.get(1) == 0;
    f_.acfSizeZ = static_cast<float>(acfSizeZ_.get(0));
    f_.eyeZ = static_cast<float>(eyeZ_.get(0));
    {
        const double h = viewHeading_.get(0) * kDegToRad, pt = viewPitch_.get(0) * kDegToRad;
        f_.look = {std::sin(h) * std::cos(pt), std::sin(pt), -std::cos(h) * std::cos(pt)};
    }

    struct LightDef {
        float x, y, z, pitchDown, yaw, inner, outer, power, ratio;
    };
    const LightDef defs[] = {
        {p.landing_l_x, p.landing_l_y, p.landing_l_z, p.landing_l_pitch_down, p.landing_l_yaw,
         p.landing_l_inner_deg, p.landing_l_outer_deg, p.landing_l_power, f_.dbgLanding},
        {p.landing_r_x, p.landing_r_y, p.landing_r_z, p.landing_r_pitch_down, p.landing_r_yaw,
         p.landing_r_inner_deg, p.landing_r_outer_deg, p.landing_r_power, f_.dbgLanding},
        {p.taxi_x, p.taxi_y, p.taxi_z, p.taxi_pitch_down, p.taxi_yaw, p.taxi_inner_deg, p.taxi_outer_deg,
         p.taxi_power, f_.dbgTaxi},
    };

    f_.numLights = 0;
    int beam = 0;
    for (const LightDef& d : defs) {
        const float power = d.power * clamp01(d.ratio);
        {
            const double pd = d.pitchDown * kDegToRad, yw = d.yaw * kDegToRad;
            FrameState::Beam& B = f_.beams[beam++];
            B.pos = add(planePos, rot.apply({d.x, d.y, d.z}));
            B.dir = rot.apply({std::cos(pd) * std::sin(yw), -std::sin(pd), -std::cos(pd) * std::cos(yw)});
            B.outerDeg = d.outer;
            B.ratio = d.power > 0 ? clamp01(d.ratio) : 0.0f;
        }
        if (power <= 0.0f || f_.numLights >= FrameState::kMaxLights) continue;
        const double pd = d.pitchDown * kDegToRad, yw = d.yaw * kDegToRad;
        const Vec3 dirAcf = {std::cos(pd) * std::sin(yw), -std::sin(pd), -std::cos(pd) * std::cos(yw)};
        SpotLight& L = f_.lights[f_.numLights++];
        L.pos = add(planePos, rot.apply({d.x, d.y, d.z}));
        L.dir = rot.apply(dirAcf);
        const float inner = std::min(d.inner, d.outer - 0.1f);
        L.cosInner = static_cast<float>(std::cos(inner * kDegToRad));
        L.cosOuter = static_cast<float>(std::cos(d.outer * kDegToRad));
        L.power = power;
    }

    return f_;
}
