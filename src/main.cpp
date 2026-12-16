// XPParticles: better in-world rain and snow for X-Plane 12.
#include "host.h"
#include "log.h"
#include "particle_rain.h"
#include "renderer.h"
#include "settings.h"
#include "sim_state.h"
#include "snow_haze.h"
#include "survey.h"
#include "updater.h"
#include "weather_test.h"

#include "XPLMDataAccess.h"
#include "XPLMDisplay.h"
#include "XPLMMenus.h"
#include "XPLMPlugin.h"
#include "XPLMProcessing.h"
#include "XPLMUtilities.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

Settings gSettings;
SimState gSim;
Renderer gRenderer;
ParticleRain gParticles;
std::string gIniPath;

std::vector<XPLMDataRef> gOwnedRefs;
bool gDrawBefore = false, gDrawAfter = false; // registered
bool gEnabled = false; // between XPluginEnable and XPluginDisable
int gDrawCalls = 0;
bool gSawAfter = false;
XPLMDataRef gModernDriver = nullptr;

XPLMMenuID gMenu = nullptr;
XPPHost* gHost = nullptr; // set when run by the loader (XPParticles.xpl)
int gItemUpdate = -1;
int gItemEnabled = -1, gItemRain = -1, gItemSnow = -1, gItemWeather = -1, gItemSolid = -1, gItemAttach = -1, gItemShell = -1, gItemStatus = -1;

struct ActiveOverride {
    DataRef ref;
    double original = 0;
    float value = 0;
};
std::vector<ActiveOverride> gActiveOverrides;

// ------------------------------------------------------------- paths

std::string parentDir(const std::string& path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string computeIniPath()
{
    char path[2048] = {0};
    XPLMGetPluginInfo(XPLMGetMyID(), nullptr, path, nullptr, nullptr);
    // .../plugins/XPParticles/win_x64/XPParticles.xpl -> .../plugins/XPParticles
    const std::string pluginDir = parentDir(parentDir(path));
    const char sep = std::string(path).find('\\') != std::string::npos ? '\\' : '/';
    return pluginDir + sep + "XPParticles.ini";
}

// ------------------------------------------------------- dataref overrides

void applyOverrides()
{
    gActiveOverrides.clear();
    for (const DatarefOverride& o : gSettings.overrides) {
        ActiveOverride a;
        if (!a.ref.find({o.name.c_str()})) {
            xppLog("Override dataref not found: %s", o.name.c_str());
            continue;
        }
        a.original = a.ref.get();
        a.value = o.value;
        a.ref.set(o.value);
        xppLog("Override %s: %g -> %g", o.name.c_str(), a.original, o.value);
        gActiveOverrides.push_back(a);
    }
}

void restoreOverrides()
{
    for (const ActiveOverride& a : gActiveOverrides) a.ref.set(a.original);
    gActiveOverrides.clear();
}

// Some sim settings get reset by X-Plane (e.g. on weather or aircraft
// changes), so overrides are re-applied once a second.
float overrideLoop(float, float, int, void*)
{
    for (const ActiveOverride& a : gActiveOverrides) {
        if (a.ref.get() != static_cast<double>(a.value)) a.ref.set(a.value);
    }
    return 1.0f;
}

// ------------------------------------------------------------- menu

void updateMenuChecks()
{
    if (!gMenu) return;
    const Params& p = gSettings.p;
    XPLMCheckMenuItem(gMenu, gItemEnabled, p.enabled != 0 ? xplm_Menu_Checked : xplm_Menu_Unchecked);
    const bool forcedRain = p.force_precip >= 0 && p.force_snow == 0;
    const bool forcedSnow = p.force_precip >= 0 && p.force_snow == 1;
    const bool weather = p.force_precip < 0;
    XPLMCheckMenuItem(gMenu, gItemRain, forcedRain ? xplm_Menu_Checked : xplm_Menu_Unchecked);
    XPLMCheckMenuItem(gMenu, gItemSnow, forcedSnow ? xplm_Menu_Checked : xplm_Menu_Unchecked);
    XPLMCheckMenuItem(gMenu, gItemWeather, weather ? xplm_Menu_Checked : xplm_Menu_Unchecked);
    XPLMCheckMenuItem(gMenu, gItemSolid, p.debug_solid != 0 ? xplm_Menu_Checked : xplm_Menu_Unchecked);
    XPLMCheckMenuItem(gMenu, gItemAttach, p.attach_to_aircraft != 0 ? xplm_Menu_Checked : xplm_Menu_Unchecked);
    XPLMCheckMenuItem(gMenu, gItemShell, p.shell_force >= 0 ? xplm_Menu_Checked : xplm_Menu_Unchecked);
}

int drawCallback(XPLMDrawingPhase, int, void*);

enum MenuItem {
    kMenuEnabled = 1, kMenuStatus, kMenuWeather, kMenuRain, kMenuSnow, kMenuSolid, kMenuAttach, kMenuShell,
    kMenuLightRain, kMenuMediumRain, kMenuHeavyRain, kMenuLightSnow, kMenuMediumSnow, kMenuHeavySnow, kMenuWeatherBack,
    kMenuReload, kMenuSave, kMenuReloadPlugin, kMenuSurvey, kMenuUpdate, kMenuSnowReport
};

XPLMFlightLoopID gSnowReportLoop = nullptr;

float snowReportLoop(float, float, int, void*)
{
    const char sep = gIniPath.find('\\') != std::string::npos ? '\\' : '/';
    writeSnowReport(parentDir(gIniPath) + sep + "XPParticles_snow.txt");
    return 0; // once
}

// Reloading the core, in steps (see wantReload).
enum ReloadStep { kNoReload, kSwitchedOff, kParticlesGone };
ReloadStep gReloading = kNoReload;
double gReloadAt = 0;     // when the next step is due (XPLMGetElapsedTime)
bool gWasOn = false;      // enabled before the reload
// After a reload the new core starts switched off too, and goes back on by itself.
bool gTurnBackOn = false;
double gTurnOnAt = -1;    // when; -1 = once the particles are loaded

// Sets X-Plane's weather, and the plugin to follow it.
void testWeather(bool snow, float amount)
{
    gSettings.p.force_precip = -1;
    gSettings.p.force_snow = -1;
    snow_haze::release(); // so the test remembers the weather's own visibility
    // Rain hides less: 6 miles in light, about 1.5 in heavy rain.
    const float vis = !snow ? 1.5f / amount : gSettings.p.snow_haze != 0 ? snow_haze::visibility(amount, gSettings.p) : 6.0f;
    weather_test::set(snow, amount, vis);
}

// The menu's line on what falls now.
float statusLoop(float, float, int, void*)
{
    static std::string shown;
    weather_test::poll();
    // (A weather test sets the visibility itself; forced snow isn't X-Plane's weather.)
    if (!weather_test::active() && !gReloading) {
        const FrameState& f = gSim.frame();
        snow_haze::update(gSettings.p.force_precip >= 0 ? 0.0f : f.precip * f.snowMix, gSettings.p);
    }
    const std::string s = gReloading ? "Now: reloading the plugin, back in about 20 seconds"
                          : gTurnBackOn ? "Now: reloaded, starting again in a few seconds"
                                        : gParticles.status();
    if (gMenu && gItemStatus >= 0 && s != shown) {
        shown = s;
        XPLMSetMenuItemName(gMenu, gItemStatus, s.c_str(), 0);
    }
    return 0.5f;
}

// Reloads the core the way that was found to work in the sim: switch the
// plugin off, reload, switch it on again. Reloading while rain or snow was
// falling crashed X-Plane 12.4.5 (updates to v0.8.12, v0.8.14 and v0.8.16),
// also when the particles were removed 5 s before. So: nothing new falls and
// what is in the air ends; then the particles go; then the core is swapped;
// and the new core waits before it goes back on (gTurnBackOn).
void wantReload()
{
    if (!gHost || gReloading) return;
    xppLog("Reloading the plugin, step 1: switched off, waiting for what is still falling");
    gWasOn = gSettings.p.enabled != 0 || gTurnBackOn;
    gTurnBackOn = false;
    gSettings.p.enabled = 0;
    snow_haze::release();
    gReloading = kSwitchedOff;
    gReloadAt = XPLMGetElapsedTime() + 6;
    updateMenuChecks();
}

void turnBackOn()
{
    gTurnBackOn = false;
    gSettings.p.enabled = 1;
    updateMenuChecks();
    xppLog("Switched on again after the reload");
}

void unregisterDrawing()
{
    if (gDrawBefore) XPLMUnregisterDrawCallback(drawCallback, xplm_Phase_Modern3D, 1, nullptr);
    if (gDrawAfter) XPLMUnregisterDrawCallback(drawCallback, xplm_Phase_Modern3D, 0, nullptr);
    gDrawBefore = gDrawAfter = false;
}

void menuHandler(void*, void* itemRef)
{
    if (gReloading) return; // about to reload
    if (gTurnBackOn) turnBackOn(); // so the click acts on the real state
    Params& p = gSettings.p;
    switch (static_cast<int>(reinterpret_cast<intptr_t>(itemRef))) {
    case kMenuEnabled: p.enabled = p.enabled != 0 ? 0.0f : 1.0f; break;
    case kMenuWeather:
        p.force_precip = -1;
        p.force_snow = -1;
        break;
    case kMenuRain:
        p.force_precip = 0.8f;
        p.force_snow = 0;
        break;
    case kMenuSnow:
        p.force_precip = 0.8f;
        p.force_snow = 1;
        break;
    case kMenuLightRain: testWeather(false, 0.25f); break;
    case kMenuMediumRain: testWeather(false, 0.55f); break;
    case kMenuHeavyRain: testWeather(false, 1.0f); break;
    case kMenuLightSnow: testWeather(true, 0.25f); break;
    case kMenuMediumSnow: testWeather(true, 0.55f); break;
    case kMenuHeavySnow: testWeather(true, 1.0f); break;
    case kMenuWeatherBack: weather_test::restore(); break;
    case kMenuSolid: p.debug_solid = p.debug_solid != 0 ? 0.0f : 1.0f; break;
    case kMenuAttach: p.attach_to_aircraft = p.attach_to_aircraft != 0 ? 0.0f : 1.0f; break;
    case kMenuShell: p.shell_force = p.shell_force >= 0 ? -1.0f : 1.0f; break;
    case kMenuReload: {
        // Keep the menu's test toggles: reloading is for trying new values
        // while e.g. rain is forced.
        const Params keep = p;
        restoreOverrides();
        gSettings.load(gIniPath);
        p.enabled = keep.enabled;
        p.force_precip = keep.force_precip;
        p.force_snow = keep.force_snow;
        p.debug_solid = keep.debug_solid;
        p.attach_to_aircraft = keep.attach_to_aircraft;
        p.shell_force = keep.shell_force;
        applyOverrides();
        if (gEnabled) gParticles.start(parentDir(gIniPath), gSettings.p, true);
        break;
    }
    case kMenuSave:
        // A new version's XPParticles.ini is in place: don't write this one's over it.
        if (updater::installed()) xppLog("Settings NOT saved: an update is waiting; load it first (Plugins > XPParticles)");
        else gSettings.save(gIniPath);
        break;
    case kMenuSurvey: {
        const char sep = gIniPath.find('\\') != std::string::npos ? '\\' : '/';
        runSurvey(parentDir(gIniPath) + sep + "XPParticles_survey.txt");
        return;
    }
    case kMenuSnowReport:
        // From the next flight loop: X-Plane's weather queries belong there.
        if (!gSnowReportLoop) {
            XPLMCreateFlightLoop_t fl = {sizeof(fl), xplm_FlightLoop_Phase_BeforeFlightModel, snowReportLoop, nullptr};
            gSnowReportLoop = XPLMCreateFlightLoop(&fl);
        }
        XPLMScheduleFlightLoop(gSnowReportLoop, -1.0f, 1);
        return;
    case kMenuReloadPlugin:
        wantReload();
        return;
    case kMenuUpdate:
        if (updater::installed()) wantReload();
        else updater::click();
        return;
    default: break;
    }
    xppLog("Menu: enabled %g, force_precip %g, force_snow %g, debug_solid %g, attach_to_aircraft %g", p.enabled, p.force_precip,
           p.force_snow, p.debug_solid, p.attach_to_aircraft);
    updateMenuChecks();
}

void createMenu()
{
    const int item = 
        gHost ? gHost->pluginsMenuItem : XPLMAppendMenuItem(XPLMFindPluginsMenu(), "XPParticles", nullptr, 0);
    gMenu = XPLMCreateMenu("XPParticles", XPLMFindPluginsMenu(), item, menuHandler, nullptr);
    auto add = [](const char* name, MenuItem id) {
        return XPLMAppendMenuItem(gMenu, name, reinterpret_cast<void*>(static_cast<intptr_t>(id)), 0);
    };
    gItemEnabled = add("Enabled", kMenuEnabled);
    XPLMAppendMenuSeparator(gMenu);
    gItemStatus = add("Now: starting", kMenuStatus);
    XPLMEnableMenuItem(gMenu, gItemStatus, 0);
    add("Weather test: light rain", kMenuLightRain);
    add("Weather test: medium rain", kMenuMediumRain);
    add("Weather test: heavy rain", kMenuHeavyRain);
    add("Weather test: light snow", kMenuLightSnow);
    add("Weather test: medium snow", kMenuMediumSnow);
    add("Weather test: heavy snow", kMenuHeavySnow);
    add("Weather test: off (put the weather back)", kMenuWeatherBack);
    XPLMAppendMenuSeparator(gMenu);
    gItemWeather = add("Follow X-Plane weather", kMenuWeather);
    gItemRain = add("Test: force rain", kMenuRain);
    gItemSnow = add("Test: force snow", kMenuSnow);
    gItemSolid = add("Test: solid white particles", kMenuSolid);
    gItemAttach = add("Test: attach rain to the aircraft (X-Plane 12.4.4+)", kMenuAttach);
    gItemShell = add("Test: snow on the aircraft", kMenuShell);
    XPLMAppendMenuSeparator(gMenu);
    add("Reload settings", kMenuReload);
    add("Save settings", kMenuSave);
    add("Write X-Plane survey (XPParticles_survey.txt)", kMenuSurvey);
    add("Write snow report (XPParticles_snow.txt)", kMenuSnowReport);
    if (gHost) {
        XPLMAppendMenuSeparator(gMenu);
        add("Reload plugin (load a new XPParticles_core)", kMenuReloadPlugin);
        gItemUpdate = add(updater::menuText().c_str(), kMenuUpdate);
    }
    updateMenuChecks();
}

// ------------------------------------------------------------- datarefs

float getParam(void* ref) { return gSettings.p.*(static_cast<const ParamInfo*>(ref)->member); }

void setParam(void* ref, float v)
{
    gSettings.p.*(static_cast<const ParamInfo*>(ref)->member) = v;
    updateMenuChecks();
}

float getDebug(void* ref) { return *static_cast<const float*>(ref); }

XPLMDataRef registerFloat(const std::string& name, XPLMGetDataf_f get, XPLMSetDataf_f set, void* refcon)
{
    XPLMDataRef r = XPLMRegisterDataAccessor(name.c_str(), xplmType_Float, set ? 1 : 0, nullptr, nullptr, get,
                                             set, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                             nullptr, refcon, refcon);
    if (r) gOwnedRefs.push_back(r);
    return r;
}

std::vector<std::string> gDatarefNames;

void registerDatarefs()
{
    for (const ParamInfo& info : Settings::table()) {
        const std::string name = std::string("xpparticles/") + info.key;
        registerFloat(name, getParam, setParam, const_cast<ParamInfo*>(&info));
        gDatarefNames.push_back(name);
    }
    // Read-only diagnostics. FrameState lives as long as the plugin.
    FrameState& f = const_cast<FrameState&>(gSim.frame());
    const struct {
        const char* name;
        float* value;
    } debug[] = {
        {"xpparticles/debug/precip", &f.precip},          {"xpparticles/debug/snow_mix", &f.snowMix},
        {"xpparticles/debug/landing_lights", &f.dbgLanding}, {"xpparticles/debug/taxi_light", &f.dbgTaxi},
        {"xpparticles/debug/temperature_c", &f.dbgTempC},  {"xpparticles/debug/daylight", &f.daylight},
        {"xpparticles/debug/sky_lux", &f.skyLux},
    };
    for (const auto& d : debug) {
        registerFloat(d.name, getDebug, nullptr, d.value);
        gDatarefNames.push_back(d.name);
    }
}

// Tell DataRefTool / DataRefEditor about our datarefs so they show up there.
float announceDatarefs(float, float, int, void*)
{
    const char* sigs[] = {"com.leecbaker.datareftool", "xplanesdk.examples.DataRefEditor"};
    for (const char* sig : sigs) {
        const XPLMPluginID id = XPLMFindPluginBySignature(sig);
        if (id == XPLM_NO_PLUGIN_ID) continue;
        for (const std::string& n : gDatarefNames)
            XPLMSendMessageToPlugin(id, 0x01000000, const_cast<char*>(n.c_str()));
    }
    return 0; // run once
}

// ------------------------------------------------------------- drawing

// Logs what the draw callback is doing, once per change.
void logDrawStatus(int status, const char* what)
{
    static int last = -1;
    if (status == last) return;
    last = status;
    xppLog("Draw callback: %s", what);
}

int drawCallback(XPLMDrawingPhase, int isBefore, void*)
{
    if (gDrawCalls++ == 0)
        xppLog("Draw callback: first call from X-Plane (%s the 3D scene)", isBefore ? "before" : "after");
    // Registered both before and after, in case X-Plane only calls one: draw
    // after when X-Plane calls that, otherwise before.
    if (!isBefore) gSawAfter = true;
    else if (gSawAfter) return 1;
    const Params& p = gSettings.p;
    if (p.enabled == 0) {
        logDrawStatus(0, "disabled in the menu");
        return 1;
    }
    const FrameState& f = gSim.update(p);
    if (f.precip <= 0.001f) {
        logDrawStatus(1, "no precipitation");
        return 1;
    }
    if (!gRenderer.ensureInit()) {
        logDrawStatus(2, "renderer failed to start (see earlier lines)");
        return 1;
    }
    logDrawStatus(3, "drawing");
    gRenderer.draw(f, p, gSim);
    return 1;
}

// Loading the particle files while X-Plane itself still starts up (from
// XPluginEnable, before the aircraft is loaded) crashed it (v0.8.6); once the
// sim runs, loading is fine. So the particles start after this many frames
// of the sim running; 0 = started.
int gStartIn = 0;

// Moves the particle rain with the camera, every frame.
float particleLoop(float, float, int, void*)
{
    if (gReloading) {
        if (XPLMGetElapsedTime() < gReloadAt) {
            // Switched off: keeps telling X-Plane that nothing falls.
            if (gReloading == kSwitchedOff) gParticles.update(gSim.update(gSettings.p), gSettings.p);
            return -1.0f;
        }
        if (gReloading == kSwitchedOff) {
            xppLog("Reloading the plugin, step 2: removing the particles");
            gParticles.stop();
            unregisterDrawing();
            gReloading = kParticlesGone;
            gReloadAt = XPLMGetElapsedTime() + 4;
            return -1.0f;
        }
        xppLog("Reloading the plugin, step 3: swapping the core");
        gHost->requestReload(); // after this callback returns
        return 0;
    }
    if (gTurnBackOn) {
        if (gTurnOnAt < 0 && gStartIn == 0) gTurnOnAt = XPLMGetElapsedTime() + 3;
        else if (gTurnOnAt >= 0 && XPLMGetElapsedTime() >= gTurnOnAt) turnBackOn();
    }
    // Where a crash after a reload happened shows in Log.txt.
    if (gStartIn == 119 || gStartIn == 60) xppLog("Frame %d since the start", 121 - gStartIn);
    if (gStartIn > 0 && --gStartIn == 0) {
        xppLog("The sim is running: loading the particles");
        gParticles.start(parentDir(gIniPath), gSettings.p, false);
    }
    gParticles.update(gSim.update(gSettings.p), gSettings.p);
    // Rain turned to snow or back: the particle files differ, so reload them.
    if (gParticles.restartWanted()) gParticles.start(parentDir(gIniPath), gSettings.p, false);
    return -1.0f;
}

// The updater's news and its menu item.
float updaterLoop(float, float, int, void*)
{
    static bool checked = false;
    if (!checked) {
        checked = true;
        if (gSettings.p.update_check != 0) updater::check(gSettings.p.update_check >= 2);
    }
    updater::poll();
    if (gMenu && gItemUpdate >= 0) XPLMSetMenuItemName(gMenu, gItemUpdate, gReloading ? "Update: loading..." : updater::menuText().c_str(), 0);
    return 0.5f;
}

// Says so in Log.txt if X-Plane never calls the 3D draw callback.
float drawWatchdog(float, float, int, void*)
{
    if (gDrawCalls == 0)
        xppLog("WARNING: X-Plane has not called the 3D draw callback in 5 seconds, so nothing can be drawn");
    return 0; // run once
}

} // namespace

PLUGIN_API int XPluginStart(char* outName, char* outSig, char* outDesc)
{
    std::strcpy(outName, "XPParticles");
    std::strcpy(outSig, "hjman65.xpparticles");
    std::strcpy(outDesc, "Realistic in-world rain and snow, lit by aircraft lights.");

    XPLMEnableFeature("XPLM_USE_NATIVE_PATHS", 1);

    gIniPath = computeIniPath();
    gSettings.load(gIniPath);
    if (gHost && gHost->haveTestState) {
        Params& p = gSettings.p;
        // -1: was on, and goes back on once this core has settled (see wantReload).
        gTurnBackOn = gHost->testState[0] < 0;
        gTurnOnAt = -1;
        p.enabled = gTurnBackOn ? 0.0f : gHost->testState[0];
        p.force_precip = gHost->testState[1];
        p.force_snow = gHost->testState[2];
        p.debug_solid = gHost->testState[3];
    }
    gSim.init();
    registerDatarefs();
    gParticles.registerDatarefs(); // before the particle OBJ is loaded
    createMenu();
    xppLog("Started v%s", XPP_VERSION);
    // Updating replaces the core file, which only the loader can reload.
    if (gHost) {
        char path[2048] = {0};
        XPLMGetPluginInfo(XPLMGetMyID(), nullptr, path, nullptr, nullptr);
        updater::init(parentDir(gIniPath), parentDir(path));
        XPLMRegisterFlightLoopCallback(updaterLoop, 15.0f, nullptr); // first: the check, once the sim runs
    }
    return 1;
}

PLUGIN_API void XPluginStop(void)
{
    if (gSnowReportLoop) XPLMDestroyFlightLoop(gSnowReportLoop);
    gSnowReportLoop = nullptr;
    XPLMUnregisterFlightLoopCallback(updaterLoop, nullptr);
    updater::shutdown();
    gParticles.unregisterDatarefs();
    if (gHost) {
        const Params& p = gSettings.p;
        gHost->haveTestState = 1;
        gHost->testState[0] = (gReloading && gWasOn) || gTurnBackOn ? -1.0f : p.enabled;
        gHost->testState[1] = p.force_precip;
        gHost->testState[2] = p.force_snow;
        gHost->testState[3] = p.debug_solid;
    }
    for (XPLMDataRef r : gOwnedRefs) XPLMUnregisterDataAccessor(r);
    gOwnedRefs.clear();
    if (gMenu) XPLMDestroyMenu(gMenu);
    gMenu = nullptr;
    xppLog("Stopped v%s", XPP_VERSION);
}

PLUGIN_API int XPluginEnable(void)
{
    gDrawCalls = 0;
    gSawAfter = false;
    gDrawBefore = XPLMRegisterDrawCallback(drawCallback, xplm_Phase_Modern3D, 1, nullptr) != 0;
    gDrawAfter = XPLMRegisterDrawCallback(drawCallback, xplm_Phase_Modern3D, 0, nullptr) != 0;
    gModernDriver = XPLMFindDataRef("sim/graphics/view/using_modern_driver");
    xppLog("Enabled. 3D draw callback registered: before %s, after %s. Graphics: %s", gDrawBefore ? "yes" : "NO",
           gDrawAfter ? "yes" : "NO",
           !gModernDriver ? "unknown" : (XPLMGetDatai(gModernDriver) ? "Vulkan/Metal" : "OpenGL"));
    XPLMRegisterFlightLoopCallback(statusLoop, 1.0f, nullptr);
    XPLMRegisterFlightLoopCallback(drawWatchdog, 5.0f, nullptr);
    gEnabled = true;
    gStartIn = 120; // not now: see gStartIn
    XPLMRegisterFlightLoopCallback(particleLoop, -1.0f, nullptr);
    applyOverrides();
    XPLMRegisterFlightLoopCallback(overrideLoop, 1.0f, nullptr);
    XPLMRegisterFlightLoopCallback(announceDatarefs, 1.0f, nullptr);
    return 1;
}

PLUGIN_API void XPluginDisable(void)
{
    unregisterDrawing();
    XPLMUnregisterFlightLoopCallback(statusLoop, nullptr);
    weather_test::leave();
    snow_haze::release();
    XPLMUnregisterFlightLoopCallback(drawWatchdog, nullptr);
    XPLMUnregisterFlightLoopCallback(particleLoop, nullptr);
    gParticles.stop();
    gEnabled = false;
    gStartIn = 0;
    XPLMUnregisterFlightLoopCallback(overrideLoop, nullptr);
    XPLMUnregisterFlightLoopCallback(announceDatarefs, nullptr);
    restoreOverrides();
}

// A new user aircraft: its lights decide where the beam rain goes.
PLUGIN_API void XPluginReceiveMessage(XPLMPluginID, int msg, void* param)
{
    // Also not at once: X-Plane may still be loading (at startup, or the
    // aircraft's scenery); a few frames later.
    if (msg == XPLM_MSG_PLANE_LOADED && reinterpret_cast<intptr_t>(param) == 0 && gEnabled) gStartIn = 120;
}

// Called by the loader before XPluginStart.
PLUGIN_API void XPPAttachHost(XPPHost* host)
{
    gHost = host && host->version == XPP_HOST_VERSION ? host : nullptr;
}
