# XPParticles

Better in-world rain and snow for X-Plane 12.

X-Plane's windshield rain effects are excellent; this plugin replaces the
rain and snow *in the world around the aircraft*:

- **Rain lights up in your landing and taxi lights.** Each drop is lit by the
  aircraft's spotlights using a water-droplet scattering model, so at night you
  see the glittering cone of rain in front of the aircraft and darkness outside it.
- **No "hyperspace warp".** Drops are fixed in the air and only drift with the wind
  and fall. Each streak is the real motion blur of the drop relative to your eye
  over a short exposure, and its light is spread along the streak, so at speed
  rain becomes faint fine lines instead of bright beams converging on you.
- **Brightness follows the sim's own lighting.** Particles are lit in real-world
  units: sky light from the sun's height and the weather, and aircraft lights
  in candela. Each frame the plugin also measures how bright X-Plane's rendered
  image is and matches it. In daylight a drop looks almost like what's behind it
  and is hard to see. At night with the landing lights on, it glows. Flashing
  or wig-wag lights flash in the rain too.
- Snow falls slowly, flutters and is drawn as soft flakes, with rain/snow chosen
  by outside air temperature.
- **Water drips off the aircraft in rain.** The plugin finds the trailing
  edges (wings, flaps, stabilizer, nacelles) and the belly in the aircraft's
  own 3D model. Each one sheds drops in proportion to the surface draining to
  it, falling to the ground. The aircraft gets wet over the first minute of
  rain and keeps dripping for a few minutes after the rain stops (`drip_*`
  settings). Parked and taxiing only: above `drip_max_speed_mps` the airflow
  blows the water away. `Log.txt` lists the places it found
  ("drip N: edge ..."). Encrypted models have nothing to read, so they don't drip.
- **Snow drifts over the ground in the wind.** Where X-Plane has snow lying
  on the ground, wind above about 10 kt carries it low along the surface,
  also across cleared runways, higher in stronger wind (`drift_*` settings).
  It needs cold, dry snow (below about 0 °C) and you near the ground.
  `Log.txt` shows X-Plane's ground snow and runway condition as they change.
- **Snow builds up on the aircraft.** The plugin builds a snow layer from the
  aircraft's own 3D model: the upward-facing surfaces open to the sky (wings,
  fuselage top, stabilizer, nacelles), one OBJ per aircraft object with the
  same animations, so it should move with flaps and other parts. Built once per
  aircraft and kept in `particles/shell_*`. In falling snow below freezing it
  covers the flat tops first, then more, patchily. It melts above 1 °C and
  blows off on the takeoff roll. Loaded parked in snow below freezing, the
  aircraft starts snowed on. In cockpit views the snow on the nose is hidden.
  **Test: snow on the aircraft** shows it fully at any time (`shell_*`
  settings).
- **Snow on the windshield, cleared by the wipers.** The plugin finds the
  wipers in the aircraft's 3D model (from their animation) and puts snow on
  the glass around them, seen from the cockpit too. It builds up in falling
  snow below freezing, faster than on the rest of the aircraft. Wherever a
  blade sweeps, the snow is gone, and it builds up again between sweeps.
  Window heat melts it. The log lists the wipers found; an aircraft whose
  wipers aren't animated in its model gets no windshield snow (`ws_*`
  settings).

Platforms: **Windows and Linux, X-Plane 12 with Vulkan.** macOS is not supported
because X-Plane doesn't allow plugins to draw 3D under Metal.

## Installing

1. Download the `XPParticles-plugin` artifact from the latest successful run on
   the repo's **Actions** tab.
2. Unzip it so you have `X-Plane 12/Resources/plugins/XPParticles/` containing
   `win_x64/XPParticles.xpl`, `win_x64/XPParticles_core.dll` and `XPParticles.ini`.
3. Start X-Plane. You'll find the plugin under **Plugins > XPParticles**.

### Updating without restarting X-Plane

The plugin looks for a new release when X-Plane starts and downloads it. Then
click **Plugins > XPParticles > Update: ... is ready** to load it at once; if you
don't, it loads the next time X-Plane starts. Your old settings are kept as
`XPParticles.ini.bak`.

`XPParticles.xpl` is a small loader. It runs a temporary copy of
`XPParticles_core.dll`, which has all of the plugin's code, so the real file
is never locked. To try a new build while the sim is running:

1. Copy the new `XPParticles_core.dll` over the old one in `win_x64/`.
2. Click **Plugins > XPParticles > Reload plugin**.

The plugin switches itself off, swaps the code and switches itself on again,
which takes about 20 seconds. Test toggles (enabled, forced rain or snow, solid
white particles) carry over; other settings are read again from
`XPParticles.ini`. If the new core fails to load, the menu shows only a
**Reload plugin** item: put a working core back and click it.

Only a change to the loader itself (`XPParticles.xpl`, rarely) needs a restart.

## How the rain is drawn (X-Plane 12)

X-Plane 12 doesn't call the plugin 3D drawing step (`xplm_Phase_Modern3D`) the
original renderer used, so that renderer draws nothing there. Rain now uses
X-Plane's own particle system: when enabled, the plugin writes a texture, a
particle system (`.pss`) and OBJs with emitters into
`plugins/XPParticles/particles/`, places them around the camera every frame,
and drives the emitters through `xpparticles/pss/*` and `xpparticles/beam/*`
datarefs. The `particle_*`, `beam_*`, `cabin_*` and `streak_align` settings
shape it; **Reload settings** rewrites and reloads the files.

X-Plane hides particles inside the cabin only for effects that belong to the
aircraft itself, not for a plugin's. So no rain starts where it would pass
close to the camera, and in cockpit and cabin views none starts where it would
fall inside the fuselage, a box set by `cabin_half_length_m` (0 = X-Plane's
size figure for the aircraft, written to Log.txt), `cabin_half_width_m` and
`cabin_half_height_m`.

## Testing and tuning

- **Falling snow brings a white haze**: it lowers X-Plane's visibility, to about
  1/4 mile in the heaviest snow (`snow_haze_heavy_sm`), and puts it back when
  the snow stops. X-Plane's real weather keeps its own reported visibility
  unless `snow_haze = 2`; `snow_haze = 0` turns this off.
- **Plugins > XPParticles > Weather test: light / medium / heavy rain or snow**
  sets X-Plane's own weather (an overcast storm cloud, the temperature and how
  hard it rains or snows), so you can compare the levels. Clouds can take up to
  a minute to change. The menu's **Now:** line shows what X-Plane reports and
  how many particles that gives. **Weather test: off** puts your weather back.
  `rain_density_curve` and `snow_density_curve` set how big the steps are;
  `particle_count`, `particle_far_count`, `snow_count`, `snow_far_count`,
  `snow_mid_count` (to 80 m) and `snow_distant_count` (to 180 m)
  set the amount in the heaviest weather (lower them for a better frame rate).
- **Plugins > XPParticles > Test: force rain / force snow** shows precipitation
  regardless of the weather. **Follow X-Plane weather** goes back to normal.
- **Test: solid white particles** draws every particle as solid white on top
  of everything. If you see nothing even then, drawing itself fails: check
  `Log.txt`.
- **Test: attach rain to the aircraft** (X-Plane 12.4.4 or newer) lets
  X-Plane carry the rain's emitters along with the aircraft instead of the
  plugin placing them in the world every frame (`attach_to_aircraft`: 0 =
  world, 1 = aircraft exterior, 2 = aircraft interior). It switches live, so
  you can compare. `Log.txt` says which is in use, or that this X-Plane is
  too old for it.
- Every setting is a live dataref `xpparticles/<name>`. Install
  [DataRefTool](https://datareftool.com/), search for `xpparticles`, change
  values while watching the effect, then **Plugins > XPParticles > Save settings**.
- Read-only `xpparticles/debug/*` datarefs show what the plugin sees
  (precipitation amount, light switches, temperature, daylight).
- Problems are written to `X-Plane 12/Log.txt` (lines start with `XPParticles:`).
- **Write X-Plane survey** writes `XPParticles_survey.txt` next to the ini: X-Plane's
  own rain settings (`sim/private/controls/rain/...`) with their values, and the
  particle system (`.pss`) files X-Plane ships. Used for development.
- **Write snow report** writes `XPParticles_snow.txt` next to the ini: the snow
  X-Plane's weather has on the ground around the aircraft (a grid about 80 km
  across, with terrain heights), the nearest airport's METAR, the weather source
  and sim date, and X-Plane's snow settings. For finding out why there is or
  isn't snow on the ground.

Useful knobs:

| Setting | What it does |
| --- | --- |
| `brightness` | Multiplier on all particle brightness (1 = physically based) |
| `light_gain` | Multiplier on how strongly the aircraft lights light up the rain |
| `ambient_gain` | Multiplier on how visible rain is from daylight alone |
| `scene_brightness` | Brightness matching reference. Raise it if rain is too bright overall, lower it if too dim |
| `exposure_ms` | Streak length. Lower = shorter, crisper streaks at speed |
| `streak_dimming` | How much streaks dim as they get longer. 1 = physical (very faint at speed), 0 = not at all |
| `rain_glow` | How much rain picks up surrounding light, so it shows as faint streaks even at night. 0 = only in the lights |
| `streak_fade_px` | Streaks longer than this (pixels at 1080p) fade out. Lower = less "warp" |
| `count_near`, `count_far` | Number of particles (density) |

On first use, `Log.txt` has a line `XPParticles: Scene buffer: ...` that says
whether X-Plane hands the plugin an HDR image. Please include it in any bug report.

### Fitting the lights to your aircraft

X-Plane doesn't tell plugins where an aircraft's lights are mounted, so the light
positions are settings (`landing_l_*`, `landing_r_*`, `taxi_*`), in metres from
the aircraft's centre of gravity: `x` right, `y` up, `z` aft (forward is
negative). Defaults suit a medium airliner.

### Turning off X-Plane's own rain particles

If X-Plane's built-in rain particles still show, find the dataref that controls
them in DataRefTool and add it to `XPParticles.ini`:

```
override sim/the/dataref/you/found = 0
```

XPParticles sets it while enabled and restores the original value when disabled.

## Building

GitHub Actions builds Windows and Linux on every push. Locally:

```
cmake -S . -B build
cmake --build build --config Release
```

The X-Plane SDK is downloaded automatically. Output goes to `build/XPParticles/`.

### Building locally with Zig (no Visual Studio needed)

[Zig](https://ziglang.org/) can build the Windows and Linux plugins from Linux.
With `zig-cc-<os>` / `zig-c++-<os>` / `zig-ar` / `zig-ranlib` wrapper scripts on
your PATH (each runs `zig cc -target x86_64-windows-gnu ...` and so on), plus Ninja:

```
cmake -S . -B build/windows -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/zig-windows.cmake
cmake --build build/windows
```

Use `cmake/zig-linux.cmake` for Linux.
