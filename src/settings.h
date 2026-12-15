// Tunable parameters.
//
// Every parameter is:
//   * loaded from / saved to XPParticles.ini (key = value),
//   * published as a writable dataref "xpparticles/<key>" so it can be tuned
//     live in the sim with DataRefTool / DataRefEditor.
#pragma once

#include <string>
#include <vector>

// X(name, default, help)
#define XPP_PARAMS(X)                                                                                  \
    X(enabled, 1.0f, "1 = draw XPParticles precipitation, 0 = off")                                    \
    X(force_precip, -1.0f, "-1 = follow X-Plane weather; 0..1 = force this precipitation amount")      \
    X(force_snow, -1.0f, "-1 = rain/snow from outside temperature; 0 = always rain; 1 = always snow")  \
    X(update_check, 2.0f, "At startup: 0 = don't look for updates; 1 = look and offer in the menu; 2 = install automatically") \
    X(debug_solid, 0.0f, "Test: 1 = draw particles as solid white on top of everything, to check drawing works") \
    X(particle_rain, 1.0f, "1 = rain with X-Plane's own particle system (XP12), 0 = off")                 \
    X(attach_to_aircraft, 0.0f, "Test (X-Plane 12.4.4+): 0 = rain placed in the world; 1 = attached to the aircraft (exterior); 2 = attached, interior space") \
    X(particle_count, 40000.0f, "Near layer: drops in the heaviest rain (max 128000)")             \
    X(particle_box_m, 10.0f, "Near layer: particles start within this distance of the camera (m)")    \
    X(particle_core_m, 3.0f, "No particles start closer than this to the camera (m)")                 \
    X(particle_width_m, 0.007f, "Near layer: streak width (m); below ~0.006 streaks vanish")           \
    X(particle_length, 0.05f, "Near layer: streak length, roughly seconds of fall (motion blur)")              \
    X(particle_alpha, 0.14f, "Near layer: streak opacity 0..1")                                         \
    X(particle_far_count, 40000.0f, "Far layer (distant veil): drops in the heaviest rain (max 128000)") \
    X(particle_far_box_m, 35.0f, "Far layer: extends this far from the camera (m)")                   \
    X(particle_far_width_m, 0.022f, "Far layer: streak width (m); wider so distant drops show")        \
    X(particle_far_length, 0.08f, "Far layer: streak length")                                           \
    X(particle_far_alpha, 0.08f, "Far layer: streak opacity 0..1")                                      \
    X(particle_life_s, 1.0f, "How long each particle lives (s); shorter = denser near the camera")       \
    X(particle_lit, 0.25f, "How much scene light (sun, sky, ambient) brightens rain, 0..1")            \
    X(particle_tint, 0.55f, "Streak colour: 1 = white (looks like snow), lower = greyer, clearer rain")      \
    X(particle_additive, 1.0f, "1 = streaks add light like clear drops catching it; 0 = painted over the scene") \
    X(cabin_half_length_m, 0.0f, "Rain-free fuselage around you in cockpit/cabin views: half its length (m); 0 = from X-Plane") \
    X(cabin_nose_m, 4.0f, "Rain-free fuselage: the nose is this far ahead of the pilot's eyes (m)") \
    X(cabin_half_width_m, 2.5f, "Rain-free fuselage: half its width (m)") \
    X(cabin_half_height_m, 2.5f, "Rain-free fuselage: half its height (m)") \
    X(particle_emissive, 0.01f, "How much streaks glow by themselves (visible at night without lights)") \
    X(particle_night_visibility, 0.2f, "How much of the sky-lit rain shows at night (0..1); lamps don't light it") \
    X(drips, 1.0f, "1 = water drips off the aircraft's trailing edges and belly in rain (and for a while after)") \
    X(drip_rate, 1.5f, "Drops per second per m2 of surface draining to an edge, when fully wet") \
    X(drip_wet_s, 60.0f, "Seconds of rain until the aircraft drips fully") \
    X(drip_dry_s, 300.0f, "After the rain: the dripping fades over about this many seconds") \
    X(drip_fall_mps, 4.5f, "How fast drips fall (m/s)") \
    X(drip_width_m, 0.009f, "Drip streak width (m)") \
    X(drip_length, 0.04f, "Drip streak length (motion blur, roughly seconds)") \
    X(drip_alpha, 0.35f, "Drip opacity 0..1") \
    X(drip_max_speed_mps, 25.0f, "Faster than this (m/s) the airflow blows the water away: no drips") \
    X(drip_min_area_m2, 1.0f, "Edges with less surface than this draining to them don't drip (m2)") \
    X(drifting_snow, 1.0f, "1 = wind blows snow lying on the ground along it, low over the surface") \
    X(drift_wind_mps, 5.0f, "Drifting starts at this wind speed (m/s; 5 = 10 kt)") \
    X(drift_full_wind_mps, 13.0f, "Drifting is at its strongest at this wind speed (m/s; 13 = 25 kt)") \
    X(drift_full_snow, 0.4f, "X-Plane's ground snow (snow_now) that counts as fully covered (0.4 = ~3 cm)") \
    X(drift_count, 8000.0f, "Drifting snow particles around you at its strongest (max 16000)") \
    X(drift_box_m, 25.0f, "Drifting snow reaches this far around you (m)") \
    X(drift_height_m, 1.2f, "How high it drifts at its strongest (m); lower in lighter wind") \
    X(drift_speed_scale, 0.7f, "Drifting snow moves at this share of the wind speed") \
    X(drift_life_s, 2.0f, "How long each drifting particle lives (s)") \
    X(drift_width_m, 0.007f, "Drifting snow streak width (m)") \
    X(drift_length, 0.03f, "Drifting snow streak length (motion blur)") \
    X(drift_alpha, 0.10f, "Drifting snow opacity 0..1") \
    X(snow_shell, 1.0f, "1 = snow builds up on the aircraft's upper surfaces (wings, fuselage, stabilizer)") \
    X(shell_force, -1.0f, "Test: -1 = snow on the aircraft follows the weather; 0..1 = this much of it, always") \
    X(shell_build_s, 1200.0f, "Seconds of heavy snowfall (below freezing) until the aircraft is fully covered") \
    X(shell_melt_s, 600.0f, "Melting: seconds to lose all of it, per degree C above 1 C") \
    X(shell_blow_mps, 15.0f, "Faster than this (m/s; 15 = 29 kt) the airflow blows the snow off") \
    X(shell_start_covered, 1.0f, "1 = when you load parked in snow below freezing, the aircraft starts snowed on") \
    X(shell_thickness_m, 0.02f, "The snow layer sits this far off the surface (m); rebuilds the shell") \
    X(shell_min_up, 0.45f, "Snow only on faces at least this upward (0..1; 0.45 = up to ~63 deg slope); rebuilds the shell") \
    X(shell_max_tris, 400000.0f, "At most this many faces in the shell (the smallest left out); rebuilds the shell") \
    X(ws_snow, 1.0f, "1 = snow on the windshield that the wipers clear (needs snow_shell and wipers in the 3D model)") \
    X(ws_build_s, 300.0f, "Seconds of heavy snowfall (below freezing) until the windshield is covered") \
    X(ws_heat_s, 60.0f, "With window heat on, seconds for it to melt the windshield snow") \
    X(beam_rain, 1.0f, "1 = extra rain glowing in the aircraft's landing and taxi light beams")      \
    X(beam_alpha, 0.015f, "Opacity of rain in the light beams 0..1")                                    \
    X(beam_density, 0.5f, "Density of beam rain relative to the near layer")                         \
    X(beam_from_aircraft, 1.0f, "1 = beam rain follows the aircraft's own landing/taxi lights (from its files); 0 = the light_* settings") \
    X(beam_upright, 1.0f, "1 = beam rain boxes stand upright; 0 = lean with the wind-blown drops (as before v0.6.2)") \
    X(beam_shape, 1.0f, "1 = beam rain boxes long and narrow along each beam; 0 = cubes") \
    X(beam_speed_scale, 1.4f, "Beam rain falls this many times faster than the rest, so it looks as fast (1 = same speed)") \
    X(beam_streak_length, 0.10f, "Streak length of rain in the light beams, roughly seconds of fall (longer = less like snow)") \
    X(beam_life_s, 0.4f, "How long each drop in a light beam glows (s); short keeps it inside the beam") \
    X(beam_start_m, 3.0f, "Beam rain starts this far from each light (m); for the light_* settings, from the nose") \
    X(beam_length_m, 200.0f, "How far along each beam rain is lit (m)")                                \
    X(beam_near_brightness, 0.05f, "Beam rain brightness right at the lamp, as a share of its brightest (0..1)") \
    X(beam_taxi_brightness, 0.35f, "Taxi and runway turnoff lights' beam rain: share of the landing lights' drops (0..1)") \
    X(beam_taxi_length_m, 100.0f, "How far along the taxi and runway turnoff lights' beams the rain reaches (m)") \
    X(beam_taxi_rise_m, 45.0f, "Like beam_rise_m, for the taxi and runway turnoff lights (m)") \
    X(beam_rise_m, 35.0f, "Beam rain is dimmer at the lamp and brightens outward, half way up at this distance (m)") \
    X(beam_falloff_m, 80.0f, "Beam rain is half as bright this far along the beam (m)")       \
    X(streak_align, 0.25f, "Tilts streaks along the flight path when slow: 0 = vertical, higher = more radial")  \
    X(streak_align_fast, 0.8f, "Same at streak_fast_mps and faster: the rain comes at you")  \
    X(streak_fast_mps, 60.0f, "Speed (m/s) at which streak_align_fast is reached (60 m/s = 117 kt)")  \
    X(wind_scale, 1.0f, "How much the sim's wind blows the rain (1 = real slant, 0 = none)")  \
    X(brightness, 1.0f, "Overall brightness multiplier for all particles (1 = physically based)")      \
    X(ambient_gain, 1.0f, "Multiplier on how visible precipitation is from daylight/sky light")        \
    X(light_gain, 1.0f, "Multiplier on how strongly landing/taxi lights light up precipitation")       \
    X(scene_match, 1.0f, "1 = match brightness to what X-Plane is rendering; 0 = use unit_scale")      \
    X(scene_brightness, 0.4f, "Typical screen brightness relative to the sky (used by scene_match)")   \
    X(unit_scale, 1.0f, "Only if scene_match = 0: X-Plane colour units per cd/m2")                     \
    X(exposure_ms, 6.0f, "Eye 'shutter time' in ms: streak length = relative speed x this")            \
    X(streak_fade_px, 150.0f, "Streaks longer than this many pixels fade out (the eye misses fast drops)") \
    X(streak_dimming, 0.15f, "How much a streak dims as it gets longer (1 = physical, very faint; 0 = none)") \
    X(rain_glow, 0.6f, "Extra rain brightness from surrounding light (city, lights, sky), x scene level") \
    X(count_near, 40000.0f, "Max particles in the near layer (at full precipitation, max 65536)")      \
    X(count_far, 20000.0f, "Max particles in the far layer (at full precipitation, max 65536)")        \
    X(near_box_m, 14.0f, "Size of the near particle volume around the camera (m)")                     \
    X(far_box_m, 40.0f, "Size of the far particle volume around the camera (m)")                       \
    X(drop_size_mm, 2.0f, "Average raindrop diameter (mm)")                                            \
    X(snow_size_mm, 8.0f, "Average snowflake diameter (mm)")                                           \
    X(rain_fall_mps, 14.0f, "Raindrop fall speed in heavy rain (m/s), beam rain too; light rain falls slower")         \
    X(rain_light_fall, 0.3f, "Drizzle falls at this share of rain_fall_mps; heavier rain faster (0..1)")         \
    X(rain_density_curve, 1.3f, "Drops = X-Plane's precipitation to this power: higher = bigger step from light to heavy rain") \
    X(snow_density_curve, 1.5f, "Flakes = X-Plane's precipitation to this power: higher = bigger step from light to heavy snow") \
    X(rain_light_opacity, 0.45f, "Opacity of the lightest rain, as a share of heavy rain's (0..1)")         \
    X(snow_fall_mps, 1.5f, "How fast flakes fall in the heaviest snow (m/s)") \
    X(snow_light_fall, 0.5f, "The lightest snow falls at this share of snow_fall_mps (1 = always the same)")                                               \
    X(snow_haze, 1.0f, "Falling snow lowers X-Plane's visibility: 0 = off, 1 = except in real weather, 2 = always") \
    X(snow_haze_heavy_sm, 0.25f, "Visibility in the heaviest snow (statute miles); lighter snow leaves more") \
    X(snow_mid_count, 48000.0f, "Snow, middle distance: flakes in the heaviest snow (max 64000); 0 = none") \
    X(snow_mid_box_m, 80.0f, "Snow, middle distance: extends this far from the camera (m)")           \
    X(snow_mid_width_m, 0.08f, "Snow, middle distance: flake size (m)")                                \
    X(snow_distant_count, 48000.0f, "Snow, far distance: flakes in the heaviest snow (max 64000); 0 = none") \
    X(snow_distant_box_m, 180.0f, "Snow, far distance: extends this far from the camera (m)")         \
    X(snow_distant_width_m, 0.16f, "Snow, far distance: flake size (m); bigger so distant flakes show") \
    X(snow_distant_speed, 2.5f, "Snow, middle and far distance: falls this many times faster than near snow (1 = true speed)") \
    X(snow_distant_alpha, 0.3f, "Snow, middle and far distance: flake opacity 0..1")                  \
    X(snow_count, 96000.0f, "Snow, near layer: flakes in the heaviest snow (max 128000)")                    \
    X(snow_far_count, 96000.0f, "Snow, far layer: flakes in the heaviest snow (max 128000)")                 \
    X(snow_width_m, 0.015f, "Snow, near layer: flake size (m)")                                         \
    X(snow_far_width_m, 0.04f, "Snow, far layer: flake size (m); bigger so distant flakes show")       \
    X(snow_alpha, 0.35f, "Snow, near layer: flake opacity 0..1")                                       \
    X(snow_far_alpha, 0.19f, "Snow, far layer: flake opacity 0..1")                                     \
    X(snow_life_s, 2.5f, "How long each flake lives (s); shorter lets snow fill closer upwind of the aircraft")   \
    X(snow_lit, 0.9f, "How much scene light brightens snow, 0..1 (white flakes catch it)")            \
    X(snow_emissive, 0.03f, "How much flakes glow by themselves, so snow shows at night outside the lights") \
    X(snow_night_visibility, 0.3f, "How much of the snow shows at night outside the lights (0..1)")   \
    X(snow_additive, 1.0f, "1 = flakes add light (never dark specks), 0 = painted over the scene")    \
    X(snow_flutter_deg, 15.0f, "How far each flake's path strays from straight (degrees): flutter")   \
    X(beam_snow_size_m, 0.025f, "Snow in the light beams: flake size (m)")                             \
    X(beam_snow_far_mrad, 0.0f, "Snow in the light beams: flakes far away drawn at least this wide (milliradians); 0 = true size") \
    X(beam_snow_fade_m, 30.0f, "Snow in the light beams: distance (m) where flakes are half as bright; further they fade out") \
    X(beam_snow_alpha, 0.5f, "Snow in the light beams: opacity at the brightest (0..1); lit flakes shine") \
    X(beam_snow_density, 0.7f, "Snow in the light beams: flakes relative to the snow around them (1 = as many; more = denser in the lights)") \
    X(snow_size_min, 0.25f, "Smallest flakes, as a share of snow_width_m / snow_far_width_m")         \
    X(snow_size_max, 1.6f, "Biggest flakes, as a share of snow_width_m / snow_far_width_m")           \
    X(beam_snow_life_s, 3.0f, "Snow in the light beams: how long each flake glows (s)")              \
    X(snow_flutter_m, 0.25f, "Sideways flutter amplitude of snowflakes (m)")                           \
    X(snow_temp_c, 1.0f, "Outside temperature (C) where rain turns to snow (blends +-1.5 C)")          \
    X(light_color_r, 1.0f, "Aircraft light color, red")                                                \
    X(light_color_g, 0.95f, "Aircraft light color, green")                                             \
    X(light_color_b, 0.85f, "Aircraft light color, blue")                                              \
    XPP_LIGHT_PARAMS(X, landing_l, -2.5f, -0.6f, -2.0f, 2.5f, 0.0f, 5.0f, 13.0f, 300000.0f)           \
    XPP_LIGHT_PARAMS(X, landing_r, 2.5f, -0.6f, -2.0f, 2.5f, 0.0f, 5.0f, 13.0f, 300000.0f)            \
    XPP_LIGHT_PARAMS(X, taxi, 0.0f, -1.2f, -3.0f, 8.0f, 0.0f, 12.0f, 30.0f, 80000.0f)

// One spotlight. Position is in aircraft coordinates relative to the CG:
// x = right, y = up, z = aft (so forward is negative z). Angles in degrees.
#define XPP_LIGHT_PARAMS(X, n, x, y, z, pitch, yaw, inner, outer, power)              \
    X(n##_x, x, "Light position, metres right of CG")                                  \
    X(n##_y, y, "Light position, metres above CG")                                     \
    X(n##_z, z, "Light position, metres aft of CG (negative = forward)")               \
    X(n##_pitch_down, pitch, "Light aim, degrees below the aircraft's nose line")      \
    X(n##_yaw, yaw, "Light aim, degrees to the right of the nose")                     \
    X(n##_inner_deg, inner, "Beam half-angle at full brightness (deg)")                \
    X(n##_outer_deg, outer, "Beam half-angle where light fades to zero (deg)")         \
    X(n##_power, power, "Peak beam intensity in candela (airliner landing ~300000, GA ~100000)")

struct Params {
#define XPP_FIELD(name, def, help) float name = def;
    XPP_PARAMS(XPP_FIELD)
#undef XPP_FIELD
};

struct ParamInfo {
    const char* key;
    float Params::*member;
    float def;
    const char* help;
};

// A sim dataref XPParticles sets while it is enabled (and restores afterwards),
// e.g. to switch off X-Plane's own rain particles. Configured in the ini as
//   override sim/some/dataref = 0
struct DatarefOverride {
    std::string name;
    float value = 0.0f;
};

class Settings {
public:
    Params p;
    std::vector<DatarefOverride> overrides;

    static const std::vector<ParamInfo>& table();

    void resetToDefaults();
    bool load(const std::string& path);
    bool save(const std::string& path) const;
};
