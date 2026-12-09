// Updates XPParticles from its GitHub releases, inside the sim: finds the
// newest release (pre-releases included), downloads its core
// (XPParticles_core.dll / .so) and XPParticles.ini, puts them in place and
// has the loader reload the core. The network work runs on a thread of its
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

// Every frame or so, on X-Plane's thread: writes the thread's news to
// Log.txt and returns true once, when a new core is in place and the plugin
// should be reloaded.
bool poll();

// The menu item's text for the current state.
std::string menuText();

// What clicking the menu item does now: check again, or install.
void click();

// Waits for the thread (before the core is unloaded).
void shutdown();

} // namespace updater
