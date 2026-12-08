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

Platforms: **Windows and Linux, X-Plane 12 with Vulkan.** macOS is not supported
because X-Plane doesn't allow plugins to draw 3D under Metal.

## Installing

1. Download the `XPParticles-plugin` artifact from the latest successful run on
   the repo's **Actions** tab.
2. Unzip it so you have `X-Plane 12/Resources/plugins/XPParticles/` containing
   `win_x64/XPParticles.xpl` and `XPParticles.ini`.
3. Start X-Plane. You'll find the plugin under **Plugins > XPParticles**.

## Testing and tuning

- **Plugins > XPParticles > Test: force rain / force snow** shows precipitation
  regardless of the weather. **Follow X-Plane weather** goes back to normal.
- Every setting is a live dataref `xpparticles/<name>`. Install
  [DataRefTool](https://datareftool.com/), search for `xpparticles`, change
  values while watching the effect, then **Plugins > XPParticles > Save settings**.
- Read-only `xpparticles/debug/*` datarefs show what the plugin sees
  (precipitation amount, light switches, temperature, daylight).
- Problems are written to `X-Plane 12/Log.txt` (lines start with `XPParticles:`).

Useful knobs:

| Setting | What it does |
| --- | --- |
| `brightness` | Multiplier on all particle brightness (1 = physically based) |
| `light_gain` | Multiplier on how strongly the aircraft lights light up the rain |
| `ambient_gain` | Multiplier on how visible rain is from daylight alone |
| `scene_brightness` | Brightness matching reference. Raise it if rain is too bright overall, lower it if too dim |
| `exposure_ms` | Streak length. Lower = shorter, crisper streaks at speed |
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
