// Falling snow hides what is far away: lowers X-Plane's own visibility to
// what snow that heavy leaves, and puts it back when the snow stops.
#pragma once

#include "settings.h"

namespace snow_haze {

// What snow this heavy (X-Plane's 0..1) leaves, in statute miles.
float visibility(float snow, const Params& p);
// Every half second or so. snow: how hard X-Plane's weather snows here (0..1).
void update(float snow, const Params& p);
// Puts the visibility from before back, if it was lowered.
void release();

} // namespace snow_haze
