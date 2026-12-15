// Updates XPParticles from its GitHub releases, inside the sim: finds the
// newest release (pre-releases included), downloads its core
// (XPParticles_core.dll / .so) and XPParticles.ini and puts them in place.
// The menu item then has the loader reload the core; otherwise the new one runs
// from X-Plane's next start. The network work runs on a thread of its
// own; everything that touches X-Plane runs in poll(), on X-Plane's thread.
#pragma once

#include <string>

namespace updater {

// pluginDir: .../plugins/XPParticles; platformDir: its win_x64 or lin_x64.
void init(const std::string& pluginDir, const std::string& platformDir);

// Looks for a newer release in the background; autoInstall: install it
// as soon as it is found.
void check(bool autoInstall);

// Downloads and installs the release check() found.
void install();

// Every frame or so, on X-Plane's thread: writes the thread's news to Log.txt.
void poll();

// Whether a new core is in place and waits for a reload (or X-Plane's next start).
bool installed();

// The menu item's text for the current state.
std::string menuText();

// What clicking the menu item does now: check again, or install.
void click();

// Waits for the thread (before the core is unloaded).
void shutdown();

} // namespace updater
