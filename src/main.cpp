// XPParticles: better in-world rain and snow for X-Plane 12.
#include "log.h"
#include "renderer.h"
#include "settings.h"
#include "sim_state.h"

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
std::string gIniPath;

std::vector<XPLMDataRef> gOwnedRefs;
bool gDrawRegistered = false;

XPLMMenuID gMenu = nullptr;
int gItemEnabled = -1, gItemRain = -1, gItemSnow = -1, gItemWeather = -1;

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
}

enum MenuItem { kMenuEnabled = 1, kMenuWeather, kMenuRain, kMenuSnow, kMenuReload, kMenuSave };

void menuHandler(void*, void* itemRef)
{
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
    case kMenuReload:
        restoreOverrides();
        gSettings.load(gIniPath);
        applyOverrides();
        break;
    case kMenuSave: gSettings.save(gIniPath); break;
    default: break;
    }
    updateMenuChecks();
}

void createMenu()
{
    const int item = XPLMAppendMenuItem(XPLMFindPluginsMenu(), "XPParticles", nullptr, 0);
    gMenu = XPLMCreateMenu("XPParticles", XPLMFindPluginsMenu(), item, menuHandler, nullptr);
    auto add = [](const char* name, MenuItem id) {
        return XPLMAppendMenuItem(gMenu, name, reinterpret_cast<void*>(static_cast<intptr_t>(id)), 0);
    };
    gItemEnabled = add("Enabled", kMenuEnabled);
    XPLMAppendMenuSeparator(gMenu);
    gItemWeather = add("Follow X-Plane weather", kMenuWeather);
    gItemRain = add("Test: force rain", kMenuRain);
    gItemSnow = add("Test: force snow", kMenuSnow);
    XPLMAppendMenuSeparator(gMenu);
    add("Reload settings", kMenuReload);
    add("Save settings", kMenuSave);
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

int drawCallback(XPLMDrawingPhase, int, void*)
{
    const Params& p = gSettings.p;
    if (p.enabled == 0) return 1;
    const FrameState& f = gSim.update(p);
    if (f.precip <= 0.001f) return 1;
    if (!gRenderer.ensureInit()) return 1;
    gRenderer.draw(f, p, gSim);
    return 1;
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
    gSim.init();
    registerDatarefs();
    createMenu();
    xppLog("Started");
    return 1;
}

PLUGIN_API void XPluginStop(void)
{
    for (XPLMDataRef r : gOwnedRefs) XPLMUnregisterDataAccessor(r);
    gOwnedRefs.clear();
    if (gMenu) XPLMDestroyMenu(gMenu);
    gMenu = nullptr;
}

PLUGIN_API int XPluginEnable(void)
{
    gDrawRegistered = XPLMRegisterDrawCallback(drawCallback, xplm_Phase_Modern3D, 0, nullptr) != 0;
    if (!gDrawRegistered)
        xppLog("Could not register the 3D drawing callback (Metal is not supported; use Vulkan on Windows/Linux)");
    applyOverrides();
    XPLMRegisterFlightLoopCallback(overrideLoop, 1.0f, nullptr);
    XPLMRegisterFlightLoopCallback(announceDatarefs, 1.0f, nullptr);
    return 1;
}

PLUGIN_API void XPluginDisable(void)
{
    if (gDrawRegistered) XPLMUnregisterDrawCallback(drawCallback, xplm_Phase_Modern3D, 0, nullptr);
    gDrawRegistered = false;
    XPLMUnregisterFlightLoopCallback(overrideLoop, nullptr);
    XPLMUnregisterFlightLoopCallback(announceDatarefs, nullptr);
    restoreOverrides();
}

PLUGIN_API void XPluginReceiveMessage(XPLMPluginID, int, void*) {}
