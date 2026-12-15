#include "snow_haze.h"

#include "log.h"

#include "XPLMDataAccess.h"
#include "XPLMProcessing.h"

#include <algorithm>
#include <cmath>

namespace snow_haze {
namespace {

XPLMDataRef gVis = nullptr, gSource = nullptr;
bool gLooked = false;
bool gActive = false;
float gBefore = 0;  // the visibility without us (statute miles)
float gWrote = 0;   // what we set it to
double gLastSnow = 0;
int gOverwritten = 0;       // how often something else replaced our value lately
double gLastOverwritten = 0;
double gQuietUntil = 0;     // after too often: hands off until then

void find()
{
    if (gLooked) return;
    gLooked = true;
    gVis = XPLMFindDataRef("sim/weather/region/visibility_reported_sm");
    gSource = XPLMFindDataRef("sim/weather/region/weather_source");
    if (gVis && !XPLMCanWriteDataRef(gVis)) gVis = nullptr;
    if (!gVis) xppLog("Snow haze: X-Plane doesn't let plugins set the visibility");
}

bool differs(float a, float b) { return std::fabs(a - b) > 0.02f * std::max(std::fabs(b), 0.1f); }

} // namespace

// Observers call snow heavy at 1/4 mile or less, moderate up to 1/2 and light
// above that: 1/4 mile at 1.0, about 0.6 at 0.55, 2 miles at 0.25.
float visibility(float snow, const Params& p)
{
    const float heavy = std::min(std::max(p.snow_haze_heavy_sm, 0.05f), 10.0f);
    const float s = std::min(std::max(snow, 0.05f), 1.0f);
    return std::min(heavy * std::pow(s, -1.5f), 50.0f);
}

void update(float snow, const Params& p)
{
    find();
    if (!gVis) return;
    // X-Plane's real weather (source 1) has the reported visibility already;
    // only with snow_haze = 2 do we change it there too.
    const bool real = gSource && XPLMGetDatai(gSource) == 1;
    if (p.enabled == 0 || p.snow_haze == 0 || (real && p.snow_haze < 2)) {
        release();
        return;
    }
    const double now = XPLMGetElapsedTime();
    if (snow > 0.02f) gLastSnow = now;
    else if (gActive && now - gLastSnow > 20) release();
    if (snow <= 0.02f || now < gQuietUntil) return;

    const float is = XPLMGetDataf(gVis);
    // Someone else changed it (you, or X-Plane): that is the weather's own now.
    if (!gActive || differs(is, gWrote)) gBefore = is;
    // If it keeps happening, X-Plane or another add-on sets it all the time:
    // taking turns would make the view (and the glow of lights) flicker.
    if (gActive && differs(is, gWrote)) {
        gOverwritten = now - gLastOverwritten < 30 ? gOverwritten + 1 : 1;
        gLastOverwritten = now;
        if (gOverwritten >= 3) {
            xppLog("Snow haze: something else keeps setting the visibility (%.2f miles); leaving it alone for 5 minutes", is);
            gActive = false;
            gOverwritten = 0;
            gQuietUntil = now + 300;
            return;
        }
    }
    const float want = std::min(visibility(snow, p), gBefore);
    if (!gActive && !differs(want, is)) return; // already as hazy as that
    if (gActive && !differs(is, gWrote) && std::fabs(want - gWrote) < 0.1f * gWrote) return; // close enough
    XPLMSetDataf(gVis, want);
    gWrote = XPLMGetDataf(gVis);
    if (!gActive) xppLog("Snow haze: visibility %.2f -> %.2f miles (snow %.2f)", gBefore, want, snow);
    gActive = true;
}

void release()
{
    if (!gActive) return;
    gActive = false;
    if (!gVis) return;
    if (!differs(XPLMGetDataf(gVis), gWrote)) XPLMSetDataf(gVis, gBefore);
    xppLog("Snow haze: off, visibility back to %.2f miles", XPLMGetDataf(gVis));
}

} // namespace snow_haze
