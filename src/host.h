// Interface between the loader (XPParticles.xpl) and the real plugin
// (XPParticles_core.dll / .so).
//
// X-Plane loads the small loader, which loads a temporary copy of the core
// and forwards X-Plane's calls to it. Because only the copy is locked, a new
// core can be copied over XPParticles_core.dll while the sim is running and
// loaded with Plugins > XPParticles > Reload plugin.
#pragma once

#define XPP_HOST_VERSION 1

struct XPPHost {
    int version;
    // Ask the loader to reload the core. Takes effect on the next flight loop,
    // never inside the caller (whose code is about to be unloaded).
    void (*requestReload)();
    // Index of the loader's "XPParticles" item in the Plugins menu, for the
    // core to hang its submenu on, so reloads don't add duplicate items.
    int pluginsMenuItem;
    // Test toggles (enabled, force_precip, force_snow, debug_solid) the core
    // hands over to its next version, so a reload keeps forced rain etc.
    int haveTestState;
    float testState[4];
};

// Exported by the core; the loader calls it right after loading the core,
// before XPluginStart.
typedef void (*XPPAttachHostFn)(XPPHost* host);
#define XPP_ATTACH_HOST_NAME "XPPAttachHost"
