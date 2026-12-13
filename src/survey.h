// One-off survey of the user's X-Plane install, for development: writes
// X-Plane's own rain settings (sim/private/controls/rain/...) and the
// particle system (.pss) files X-Plane ships to a text report.
#pragma once

#include <string>

// Writes the report to reportPath and returns true on success.
bool runSurvey(const std::string& reportPath);

// Writes what X-Plane knows about snow on the ground around the aircraft
// (its weather's snow cover on a grid, the nearest METAR, the weather source
// and date, its snow settings). Call it from a flight loop: X-Plane's
// weather queries aren't meant for other callbacks.
bool writeSnowReport(const std::string& reportPath);
