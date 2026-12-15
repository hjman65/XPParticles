// Plugins > XPParticles > Weather test: sets X-Plane's own weather (clouds,
// temperature, precipitation) to light, medium or heavy rain or snow, so the
// whole chain from X-Plane's weather to our particles can be checked.
#pragma once

namespace weather_test {

// amount: X-Plane's rain_percent, 0..1. The first call remembers the weather
// there was.
void set(bool snow, float amount);
// Puts the remembered weather back, if a test is on.
void restore();
bool active();
// Call now and then: logs what X-Plane makes of the test weather.
void poll();

} // namespace weather_test
