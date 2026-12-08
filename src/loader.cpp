// XPParticles loader: the .xpl X-Plane loads. It runs a temporary copy of
// XPParticles_core.dll (.so on Linux) and forwards X-Plane's calls to it, so
// a new core can be dropped in and reloaded without restarting the sim.
#include "host.h"

#include "XPLMMenus.h"
#include "XPLMPlugin.h"
#include "XPLMProcessing.h"
#include "XPLMUtilities.h"

#include <cstdio>
#include <cstring>
#include <string>

#if IBM
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {

#if IBM
const char* kCoreFile = "XPParticles_core.dll";
const char* kLiveFile = "XPParticles_core.live.dll";
#else
const char* kCoreFile = "XPParticles_core.so";
const char* kLiveFile = "XPParticles_core.live.so";
#endif

typedef int (*StartFn)(char*, char*, char*);
typedef void (*VoidFn)();
typedef int (*EnableFn)();
typedef void (*MessageFn)(XPLMPluginID, int, void*);

struct Core {
    void* lib = nullptr;
    StartFn start = nullptr;
    VoidFn stop = nullptr;
    EnableFn enable = nullptr;
    VoidFn disable = nullptr;
    MessageFn message = nullptr;
    bool started = false;
};

Core gCore;
std::string gDir; // platform folder, with trailing separator
bool gEnabled = false;
XPPHost gHost = {};
XPLMFlightLoopID gReloadLoop = nullptr;
XPLMMenuID gFallbackMenu = nullptr; // only while the core is not running
void createFallbackMenu();

void logf(const std::string& msg)
{
    XPLMDebugString(("XPParticles loader: " + msg + "\n").c_str());
}

#if IBM
std::wstring wide(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n : 1, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}
bool copyFile(const std::string& from, const std::string& to)
{
    return CopyFileW(wide(from).c_str(), wide(to).c_str(), FALSE) != 0;
}
void* openLib(const std::string& path) { return LoadLibraryW(wide(path).c_str()); }
void* sym(void* lib, const char* name)
{
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name));
}
void closeLib(void* lib) { FreeLibrary(static_cast<HMODULE>(lib)); }
std::string libError()
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "Windows error %lu", GetLastError());
    return buf;
}
#else
bool copyFile(const std::string& from, const std::string& to)
{
    FILE* in = std::fopen(from.c_str(), "rb");
    if (!in) return false;
    // Unlink first: overwriting a mapped .so in place can crash the process.
    std::remove(to.c_str());
    FILE* out = std::fopen(to.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        return false;
    }
    char buf[65536];
    size_t n;
    bool ok = true;
    while ((n = std::fread(buf, 1, sizeof(buf), in)) > 0) ok = ok && std::fwrite(buf, 1, n, out) == n;
    std::fclose(in);
    ok = std::fclose(out) == 0 && ok;
    return ok;
}
void* openLib(const std::string& path) { return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL); }
void* sym(void* lib, const char* name) { return dlsym(lib, name); }
void closeLib(void* lib) { dlclose(lib); }
std::string libError()
{
    const char* e = dlerror();
    return e ? e : "unknown error";
}
#endif

bool loadCore()
{
    const std::string src = gDir + kCoreFile, live = gDir + kLiveFile;
    if (!copyFile(src, live)) {
        logf("could not copy " + src + " (is it there?)");
        return false;
    }
    void* lib = openLib(live);
    if (!lib) {
        logf("could not load the core: " + libError());
        return false;
    }
    Core c;
    c.lib = lib;
    c.start = reinterpret_cast<StartFn>(sym(lib, "XPluginStart"));
    c.stop = reinterpret_cast<VoidFn>(sym(lib, "XPluginStop"));
    c.enable = reinterpret_cast<EnableFn>(sym(lib, "XPluginEnable"));
    c.disable = reinterpret_cast<VoidFn>(sym(lib, "XPluginDisable"));
    c.message = reinterpret_cast<MessageFn>(sym(lib, "XPluginReceiveMessage"));
    const XPPAttachHostFn attach = reinterpret_cast<XPPAttachHostFn>(sym(lib, XPP_ATTACH_HOST_NAME));
    if (!c.start || !c.stop || !c.enable || !c.disable || !attach) {
        logf(src + " is not an XPParticles core");
        closeLib(lib);
        return false;
    }
    attach(&gHost);
    gCore = c;
    return true;
}

void unloadCore()
{
    if (!gCore.lib) return;
    if (gCore.started) {
        if (gEnabled) gCore.disable();
        gCore.stop();
    }
    closeLib(gCore.lib);
    gCore = Core();
}

bool startCore(char* outName, char* outSig, char* outDesc)
{
    if (!gCore.lib) return false;
    gCore.started = gCore.start(outName, outSig, outDesc) != 0;
    if (!gCore.started) logf("the core failed to start");
    return gCore.started;
}

float reloadLoop(float, float, int, void*)
{
    logf(std::string("reloading ") + kCoreFile);
    unloadCore();
    if (gFallbackMenu) XPLMDestroyMenu(gFallbackMenu);
    gFallbackMenu = nullptr;
    char name[256], sig[256], desc[256];
    if (loadCore() && startCore(name, sig, desc)) {
        if (gEnabled) gCore.enable();
        logf("reloaded");
    } else {
        logf("reload failed; fix the core and use Plugins > XPParticles > Reload plugin again");
        createFallbackMenu();
    }
    return 0; // run once
}

void requestReload()
{
    if (gReloadLoop) XPLMScheduleFlightLoop(gReloadLoop, -1.0f, 1);
}

// Shown only if the core can't be loaded, so a reload is still possible.
void fallbackMenuHandler(void*, void*) { requestReload(); }

void createFallbackMenu()
{
    gFallbackMenu = XPLMCreateMenu("XPParticles", XPLMFindPluginsMenu(), gHost.pluginsMenuItem, fallbackMenuHandler,
                                   nullptr);
    XPLMAppendMenuItem(gFallbackMenu, "Reload plugin (core failed to load, see Log.txt)", nullptr, 0);
}

} // namespace

PLUGIN_API int XPluginStart(char* outName, char* outSig, char* outDesc)
{
    std::strcpy(outName, "XPParticles");
    std::strcpy(outSig, "hjman65.xpparticles");
    std::strcpy(outDesc, "Realistic in-world rain and snow, lit by aircraft lights.");
    XPLMEnableFeature("XPLM_USE_NATIVE_PATHS", 1);

    char path[2048] = {0};
    XPLMGetPluginInfo(XPLMGetMyID(), nullptr, path, nullptr, nullptr);
    std::string p(path);
    const size_t slash = p.find_last_of("/\\");
    gDir = slash == std::string::npos ? std::string() : p.substr(0, slash + 1);

    XPLMCreateFlightLoop_t fl = {sizeof(fl), xplm_FlightLoop_Phase_BeforeFlightModel, reloadLoop, nullptr};
    gReloadLoop = XPLMCreateFlightLoop(&fl);

    gHost.version = XPP_HOST_VERSION;
    gHost.requestReload = requestReload;
    gHost.pluginsMenuItem = XPLMAppendMenuItem(XPLMFindPluginsMenu(), "XPParticles", nullptr, 0);

    if (loadCore() && startCore(outName, outSig, outDesc)) return 1;

    // Stay loaded with just a reload item, so a fixed core can be dropped in.
    createFallbackMenu();
    return 1;
}

PLUGIN_API void XPluginStop(void)
{
    unloadCore();
    if (gFallbackMenu) XPLMDestroyMenu(gFallbackMenu);
    gFallbackMenu = nullptr;
    if (gReloadLoop) XPLMDestroyFlightLoop(gReloadLoop);
    gReloadLoop = nullptr;
}

PLUGIN_API int XPluginEnable(void)
{
    gEnabled = true;
    if (gCore.started) return gCore.enable();
    return 1;
}

PLUGIN_API void XPluginDisable(void)
{
    if (gCore.started) gCore.disable();
    gEnabled = false;
}

PLUGIN_API void XPluginReceiveMessage(XPLMPluginID from, int msg, void* param)
{
    if (gCore.started && gCore.message) gCore.message(from, msg, param);
}
