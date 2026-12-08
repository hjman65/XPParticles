// One-off survey of the user's X-Plane install, for development: writes
// X-Plane's own rain settings (sim/private/controls/rain/...) and the
// particle system (.pss) files X-Plane ships to a text report.
#pragma once

#include <string>

// Writes the report to reportPath and returns true on success.
bool runSurvey(const std::string& reportPath);
