#include "renderer.h"

#include "log.h"

#include "XPLMGraphics.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// How it works
//
// Particles live in a cube of side `box` that is tiled infinitely through the
// air mass and wrapped around the camera. Each particle is fixed in the air
// (it only moves with the wind and its own fall speed), so flying through it
// gives true parallax instead of the "warp tunnel" look.
//
// Each particle is drawn as a screen-space capsule from where it is now to
// where it was `exposure` seconds ago relative to the camera, which is the
// motion blur an eye sees. The particle's light is spread over the whole
// streak (energy conserving), so fast, long streaks get faint instead of
// becoming bright lines. Particles are lit by daylight and by the aircraft's
// landing/taxi spotlights using a water-droplet scattering phase function,
// which makes rain glow in the beams the way it does in real life.
//
// The vertex shader works in camera-relative coordinates: view-space position
// is just mat3(modelview) * offset, which keeps full float precision even far
// from the scenery origin.
// ---------------------------------------------------------------------------

const char* kVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aCorner; // x: 0 = head, 1 = tail; y: -1/+1 = side
layout(location = 1) in vec4 aSeed;   // xyz: position in the unit cell; w: random

uniform mat4 uMV;
uniform mat4 uProj;
uniform vec2 uViewport;
uniform vec3 uPhase;     // (camera - wind drift) mod box
uniform float uFall;     // fall distance mod (10 * box)
uniform float uBox;
uniform vec2 uFade;      // outer fade start/end radius
uniform vec2 uHole;      // inner fade start/end radius (0,0 = none)
uniform vec3 uWind;
uniform vec3 uCamVel;
uniform float uFallSpeed;
uniform float uExposure;
uniform float uDropSize;
uniform float uTime;
uniform float uSnow;
uniform float uFlutter;
uniform int uNumLights;
uniform vec4 uLightPos[4];   // xyz: relative to camera; w: power
uniform vec4 uLightDir[4];   // xyz: direction; w: cos(outer)
uniform vec4 uLightColor[4]; // rgb: color; w: cos(inner)
uniform vec3 uAmbient;
uniform float uBrightness;
uniform vec2 uOpacity;       // rain, snow

noperspective out vec2 vLocal;
flat out float vLen;
flat out float vHalfW;
flat out vec4 vColor;

const float PI = 3.14159265;
const float NEAR = 0.05;

// Henyey-Greenstein phase function.
float hg(float g, float c)
{
    float d = 1.0 + g * g - 2.0 * g * c;
    return (1.0 - g * g) / (4.0 * PI * d * sqrt(d));
}

void cull()
{
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    vLocal = vec2(0.0);
    vLen = 0.0;
    vHalfW = 0.0;
    vColor = vec4(0.0);
}

void main()
{
    float rnd = aSeed.w;
    // Per-particle fall speed factor, quantised to tenths so the wrap of
    // uFall at 10 * box stays seamless.
    float k = (7.0 + floor(rnd * 7.0)) / 10.0;

    vec3 cell = aSeed.xyz - (uPhase + vec3(0.0, uFall * k, 0.0)) / uBox;
    vec3 d = (fract(cell + 0.5) - 0.5) * uBox; // offset from camera (m)

    // Snowflakes flutter sideways.
    float fr = 0.6 + rnd;
    float p1 = uTime * fr * 1.7 + aSeed.y * 37.0;
    float p2 = uTime * fr * 1.3 + aSeed.z * 53.0;
    float flut = uSnow * uFlutter;
    d += flut * vec3(sin(p1), 0.0, cos(p2));
    vec3 flutterVel = flut * vec3(fr * 1.7 * cos(p1), 0.0, -fr * 1.3 * sin(p2));

    float r = length(d);
    float fade = 1.0 - smoothstep(uFade.x, uFade.y, r);
    if (uHole.y > 0.0) fade *= smoothstep(uHole.x, uHole.y, r);
    fade *= smoothstep(0.25, 0.9, r); // nothing right in front of the eye
    if (fade <= 0.001) { cull(); return; }

    // Motion blur: segment from now back to where the particle was relative
    // to the camera one exposure ago.
    vec3 vel = uWind + vec3(0.0, -uFallSpeed * k, 0.0) + flutterVel;
    vec3 rel = vel - uCamVel;
    mat3 R = mat3(uMV);
    vec3 a = R * d;
    vec3 b = R * (d - rel * uExposure);
    float headDist = length(a);

    if (a.z > -NEAR && b.z > -NEAR) { cull(); return; }
    if (a.z > -NEAR) a = mix(b, a, (b.z + NEAR) / (b.z - a.z));
    else if (b.z > -NEAR) b = mix(a, b, (a.z + NEAR) / (a.z - b.z));

    vec4 ca = uProj * vec4(a, 1.0);
    vec4 cb = uProj * vec4(b, 1.0);
    vec2 sa = (ca.xy / ca.w * 0.5 + 0.5) * uViewport;
    vec2 sb = (cb.xy / cb.w * 0.5 + 0.5) * uViewport;

    float size = uDropSize * mix(0.6 + 0.8 * rnd, 0.5 + rnd, uSnow);
    float focalPx = abs(uProj[1][1]) * 0.5 * uViewport.y;
    float dpx = size * focalPx / max(headDist, NEAR);
    float wpx = max(dpx, 1.0);

    vec2 seg = sb - sa;
    float len = length(seg);
    vec2 dir = len > 1e-3 ? seg / len : vec2(1.0, 0.0);
    vec2 perp = vec2(-dir.y, dir.x);

    // Energy conservation: a drop's light is spread over its streak.
    float energy = (dpx * dpx) / (wpx * (wpx + len));

    // Lighting
    vec3 toCam = -d / max(r, 1e-3);
    vec3 col = uAmbient * mix(1.0, 3.0, uSnow);
    for (int i = 0; i < 4; ++i) {
        if (i >= uNumLights) break;
        vec3 lv = d - uLightPos[i].xyz;
        float ld = length(lv);
        vec3 l = lv / max(ld, 1e-3);
        float cone = smoothstep(uLightDir[i].w, uLightColor[i].w, dot(l, uLightDir[i].xyz));
        float c = dot(l, toCam);
        // Water drops: strong forward peak plus a back-reflection lobe.
        float phRain = 4.0 * PI * (0.55 * hg(0.8, c) + 0.30 * hg(-0.6, c)) + 0.15;
        float phSnow = 4.0 * PI * 0.5 * hg(0.5, c) + 0.5;
        float ph = mix(phRain, phSnow, uSnow);
        col += uLightColor[i].rgb * uLightPos[i].w * cone * ph / (ld * ld + 0.5);
    }

    float amount = clamp(energy * fade, 0.0, 1.0);
    float opacity = mix(uOpacity.x, uOpacity.y, uSnow);
    vColor = vec4(col * uBrightness * amount, opacity * amount);
    if (max(max(vColor.r, vColor.g), max(vColor.b, vColor.a)) < 1.0 / 2048.0) { cull(); return; }

    float halfW = 0.5 * wpx + 1.0; // +1 px for anti-aliasing
    vec2 base = aCorner.x < 0.5 ? sa - dir * halfW : sb + dir * halfW;
    vec2 pix = base + perp * aCorner.y * halfW;
    vec4 clip = aCorner.x < 0.5 ? ca : cb;
    vec2 ndc = pix / uViewport * 2.0 - 1.0;
    gl_Position = vec4(ndc * clip.w, clip.z, clip.w);

    vec2 rp = pix - sa;
    vLocal = vec2(dot(rp, dir), dot(rp, perp));
    vLen = len;
    vHalfW = 0.5 * wpx;
}
)GLSL";

const char* kFragmentShader = R"GLSL(
#version 330 core
noperspective in vec2 vLocal;
flat in float vLen;
flat in float vHalfW;
flat in vec4 vColor;

uniform float uSnow;

out vec4 fragColor;

void main()
{
    // Distance to the streak's centre segment (capsule), in pixels.
    float t = clamp(vLocal.x, 0.0, vLen);
    float dist = length(vec2(vLocal.x - t, vLocal.y));
    float edge = mix(0.75, 0.5 + 0.5 * vHalfW, uSnow); // snow is softer
    float cov = 1.0 - smoothstep(vHalfW - edge, vHalfW + edge, dist);
    if (cov <= 0.0) discard;
    fragColor = vColor * cov; // premultiplied alpha
}
)GLSL";

GLuint compile(GLenum type, const char* src, const char* label)
{
    GLuint s = xglCreateShader(type);
    xglShaderSource(s, 1, &src, nullptr);
    xglCompileShader(s);
    GLint ok = 0;
    xglGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint n = 0;
        xglGetShaderiv(s, GL_INFO_LOG_LENGTH, &n);
        std::vector<GLchar> log(static_cast<size_t>(std::max(n, 1)) + 1, 0);
        xglGetShaderInfoLog(s, n, nullptr, log.data());
        xppLog("%s shader failed to compile:\n%s", label, log.data());
        xglDeleteShader(s);
        return 0;
    }
    return s;
}

// Deterministic random numbers so the particle field is the same every run.
struct XorShift {
    uint32_t s;
    float next()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s >> 8) / 16777216.0f;
    }
};

double wrapPositive(double v, double m)
{
    double r = std::fmod(v, m);
    return r < 0 ? r + m : r;
}

} // namespace

bool Renderer::ensureInit()
{
    if (!tried_) {
        tried_ = true;
        ok_ = initGL();
        if (!ok_) xppLog("Renderer could not start; precipitation drawing is disabled");
    }
    return ok_;
}

bool Renderer::buildProgram()
{
    GLuint vs = compile(GL_VERTEX_SHADER, kVertexShader, "Vertex");
    GLuint fs = compile(GL_FRAGMENT_SHADER, kFragmentShader, "Fragment");
    if (!vs || !fs) {
        if (vs) xglDeleteShader(vs);
        if (fs) xglDeleteShader(fs);
        return false;
    }
    program_ = xglCreateProgram();
    xglAttachShader(program_, vs);
    xglAttachShader(program_, fs);
    xglLinkProgram(program_);
    xglDeleteShader(vs);
    xglDeleteShader(fs);

    GLint ok = 0;
    xglGetProgramiv(program_, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint n = 0;
        xglGetProgramiv(program_, GL_INFO_LOG_LENGTH, &n);
        std::vector<GLchar> log(static_cast<size_t>(std::max(n, 1)) + 1, 0);
        xglGetProgramInfoLog(program_, n, nullptr, log.data());
        xppLog("Shader program failed to link:\n%s", log.data());
        xglDeleteProgram(program_);
        program_ = 0;
        return false;
    }

    auto loc = [this](const char* n) { return xglGetUniformLocation(program_, n); };
    u_.mv = loc("uMV");
    u_.proj = loc("uProj");
    u_.viewport = loc("uViewport");
    u_.phase = loc("uPhase");
    u_.fall = loc("uFall");
    u_.box = loc("uBox");
    u_.fade = loc("uFade");
    u_.hole = loc("uHole");
    u_.wind = loc("uWind");
    u_.camVel = loc("uCamVel");
    u_.fallSpeed = loc("uFallSpeed");
    u_.exposure = loc("uExposure");
    u_.dropSize = loc("uDropSize");
    u_.time = loc("uTime");
    u_.snow = loc("uSnow");
    u_.flutter = loc("uFlutter");
    u_.numLights = loc("uNumLights");
    u_.lightPos = loc("uLightPos");
    u_.lightDir = loc("uLightDir");
    u_.lightColor = loc("uLightColor");
    u_.ambient = loc("uAmbient");
    u_.brightness = loc("uBrightness");
    u_.opacity = loc("uOpacity");
    return true;
}

bool Renderer::initGL()
{
    if (!xppLoadGL()) return false;

    auto str = [](GLenum e) {
        const GLubyte* s = xglGetString(e);
        return s ? reinterpret_cast<const char*>(s) : "?";
    };
    xppLog("OpenGL: %s | %s | %s", str(GL_VENDOR), str(GL_RENDERER), str(GL_VERSION));

    if (!buildProgram()) return false;

    GLint prevVao = 0, prevBuf = 0;
    xglGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    xglGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevBuf);

    xglGenVertexArrays(1, &vao_);
    xglBindVertexArray(vao_);

    const float corners[] = {0, -1, 0, 1, 1, -1, 1, 1}; // triangle strip
    xglGenBuffers(1, &cornerVbo_);
    xglBindBuffer(GL_ARRAY_BUFFER, cornerVbo_);
    xglBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    xglEnableVertexAttribArray(0);
    xglVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    xglVertexAttribDivisor(0, 0);

    // Two independent random fields: near layer, then far layer.
    std::vector<float> seeds(static_cast<size_t>(kMaxPerLayer) * 2 * 4);
    XorShift rng{0x9E3779B9u};
    for (float& v : seeds) v = rng.next();
    xglGenBuffers(1, &instanceVbo_);
    xglBindBuffer(GL_ARRAY_BUFFER, instanceVbo_);
    xglBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(seeds.size() * sizeof(float)), seeds.data(),
                  GL_STATIC_DRAW);
    xglEnableVertexAttribArray(1);
    xglVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    xglVertexAttribDivisor(1, 1);

    xglBindVertexArray(static_cast<GLuint>(prevVao));
    xglBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevBuf));

    const GLenum err = xglGetError();
    if (err != GL_NO_ERROR) xppLog("OpenGL error 0x%x during setup", err);
    xppLog("Renderer ready");
    return true;
}

void Renderer::draw(const FrameState& f, const Params& p, SimState& sim)
{
    float mv[16], proj[16];
    int vp[4] = {0, 0, 0, 0};
    if (sim.modelview.getFloats(mv, 16) != 16 || sim.projection.getFloats(proj, 16) != 16) return;
    if (sim.viewport.getInts(vp, 4) != 4 || vp[2] <= 0 || vp[3] <= 0) return;
    const bool reverseZ = sim.reverseZ.get(0) != 0;

    // Camera position in local coordinates: -R^T * t from the modelview.
    double cam[3];
    for (int i = 0; i < 3; ++i) {
        cam[i] = -(static_cast<double>(mv[i * 4 + 0]) * mv[12] + static_cast<double>(mv[i * 4 + 1]) * mv[13] +
                   static_cast<double>(mv[i * 4 + 2]) * mv[14]);
    }

    // Lights relative to the camera.
    float lightPos[16] = {0}, lightDir[16] = {0}, lightColor[16] = {0};
    for (int i = 0; i < f.numLights; ++i) {
        const SpotLight& L = f.lights[i];
        lightPos[i * 4 + 0] = static_cast<float>(L.pos.x - cam[0]);
        lightPos[i * 4 + 1] = static_cast<float>(L.pos.y - cam[1]);
        lightPos[i * 4 + 2] = static_cast<float>(L.pos.z - cam[2]);
        lightPos[i * 4 + 3] = L.power * p.light_gain;
        lightDir[i * 4 + 0] = static_cast<float>(L.dir.x);
        lightDir[i * 4 + 1] = static_cast<float>(L.dir.y);
        lightDir[i * 4 + 2] = static_cast<float>(L.dir.z);
        lightDir[i * 4 + 3] = L.cosOuter;
        lightColor[i * 4 + 0] = p.light_color_r;
        lightColor[i * 4 + 1] = p.light_color_g;
        lightColor[i * 4 + 2] = p.light_color_b;
        lightColor[i * 4 + 3] = L.cosInner;
    }

    // Sky light: dimmer under heavy precipitation, a little left at night.
    const float amb = p.ambient_gain * (0.01f + f.daylight * (1.0f - 0.5f * f.precip));

    // --- GL state (restored at the end)
    GLint prevProgram = 0, prevVao = 0, prevBuf = 0;
    xglGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    xglGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    xglGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevBuf);
    const GLboolean cullWasOn = xglIsEnabled(GL_CULL_FACE);

    XPLMSetGraphicsState(0 /*fog*/, 0 /*tex units*/, 0 /*lighting*/, 0 /*alpha test*/, 1 /*blend*/,
                         1 /*depth test*/, 0 /*depth write*/);
    xglDisable(GL_CULL_FACE);
    xglDepthMask(GL_FALSE);
    xglDepthFunc(reverseZ ? GL_GEQUAL : GL_LEQUAL);
    // Premultiplied alpha; leave the destination alpha channel untouched.
    xglBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);

    xglUseProgram(program_);
    xglUniformMatrix4fv(u_.mv, 1, GL_FALSE, mv);
    xglUniformMatrix4fv(u_.proj, 1, GL_FALSE, proj);
    xglUniform2f(u_.viewport, static_cast<float>(vp[2]), static_cast<float>(vp[3]));
    xglUniform3f(u_.wind, static_cast<float>(f.wind.x), static_cast<float>(f.wind.y), static_cast<float>(f.wind.z));
    xglUniform3f(u_.camVel, static_cast<float>(f.cameraVel.x), static_cast<float>(f.cameraVel.y),
                 static_cast<float>(f.cameraVel.z));
    xglUniform1f(u_.fallSpeed, f.fallSpeed);
    xglUniform1f(u_.exposure, p.exposure_ms * 0.001f);
    xglUniform1f(u_.dropSize, (p.drop_size_mm + (p.snow_size_mm - p.drop_size_mm) * f.snowMix) * 0.001f);
    xglUniform1f(u_.time, f.animTime);
    xglUniform1f(u_.snow, f.snowMix);
    xglUniform1f(u_.flutter, p.snow_flutter_m);
    xglUniform1i(u_.numLights, f.numLights);
    xglUniform4fv(u_.lightPos, FrameState::kMaxLights, lightPos);
    xglUniform4fv(u_.lightDir, FrameState::kMaxLights, lightDir);
    xglUniform4fv(u_.lightColor, FrameState::kMaxLights, lightColor);
    xglUniform3f(u_.ambient, 0.55f * amb, 0.60f * amb, 0.68f * amb);
    xglUniform1f(u_.brightness, p.brightness);
    xglUniform2f(u_.opacity, p.rain_opacity, p.snow_opacity);

    xglBindVertexArray(vao_);
    xglBindBuffer(GL_ARRAY_BUFFER, instanceVbo_);

    struct Layer {
        float box, count;
        float holeStart, holeEnd;
        int seedOffset;
    };
    const float nearBox = std::max(p.near_box_m, 2.0f);
    const float farBox = std::max(p.far_box_m, nearBox * 1.5f);
    const Layer layers[] = {
        {farBox, p.count_far, 0.3f * nearBox, 0.5f * nearBox, kMaxPerLayer},
        {nearBox, p.count_near, 0.0f, 0.0f, 0},
    };

    for (const Layer& L : layers) {
        const int count =
            static_cast<int>(std::min(std::max(L.count, 0.0f), static_cast<float>(kMaxPerLayer)) * f.precip);
        if (count <= 0) continue;

        const double b = L.box;
        xglUniform1f(u_.box, L.box);
        xglUniform3f(u_.phase, static_cast<float>(wrapPositive(cam[0] - f.windOffset.x, b)),
                     static_cast<float>(wrapPositive(cam[1] - f.windOffset.y, b)),
                     static_cast<float>(wrapPositive(cam[2] - f.windOffset.z, b)));
        xglUniform1f(u_.fall, static_cast<float>(wrapPositive(f.fallOffset, 10.0 * b)));
        xglUniform2f(u_.fade, 0.3f * L.box, 0.5f * L.box);
        xglUniform2f(u_.hole, L.holeStart, L.holeEnd);

        const size_t offset = static_cast<size_t>(L.seedOffset) * 4 * sizeof(float);
        xglVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, reinterpret_cast<const void*>(offset));
        xglDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count);
    }

    // --- Restore
    xglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (cullWasOn) xglEnable(GL_CULL_FACE);
    xglBindVertexArray(static_cast<GLuint>(prevVao));
    xglBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevBuf));
    xglUseProgram(static_cast<GLuint>(prevProgram));

    const GLenum err = xglGetError();
    if (err != GL_NO_ERROR && glErrorsLogged_ < 5) {
        ++glErrorsLogged_;
        xppLog("OpenGL error 0x%x while drawing", err);
    }
}
