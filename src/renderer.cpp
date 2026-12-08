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
uniform float uBrightness;
uniform float uAmbientGain;
uniform float uStreakFade; // px
uniform float uStreakDim;  // 1 = energy-conserving streaks, 0 = no dimming with length
uniform float uRainGlow;
uniform int uDebugSolid;   // 1 = draw every particle opaque white (test mode)

// Brightness matching. Lighting is computed in real units (cd/m2) and
// converted to X-Plane's colour units with k. With auto scale, k is measured
// every frame: average brightness of what X-Plane rendered divided by the
// average brightness the sky model predicts.
uniform sampler2D uScene;    // small mipmapped copy of the frame so far
uniform int uSceneOk;
uniform float uSceneMaxLod;
uniform int uAutoScale;
uniform float uUnitScale;    // fixed k when not auto
uniform float uSkyLum;       // modelled sky luminance (cd/m2)
uniform float uSceneRefLum;  // modelled average scene luminance (cd/m2)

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
    float fallK = (7.0 + floor(rnd * 7.0)) / 10.0;

    vec3 cell = aSeed.xyz - (uPhase + vec3(0.0, uFall * fallK, 0.0)) / uBox;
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
    vec3 vel = uWind + vec3(0.0, -uFallSpeed * fallK, 0.0) + flutterVel;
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

    // Energy conservation: a drop's light is spread over its streak. Fully
    // physical (uStreakDim = 1) makes streaks at speed almost invisible; the
    // eye and cameras see them more clearly, so this can be relaxed.
    float energy = (dpx * dpx) / (wpx * (wpx + len * uStreakDim));

    // --- Brightness scale (X-Plane colour units per cd/m2) and background
    const vec3 LUMA = vec3(0.2126, 0.7152, 0.0722);
    const vec3 SKY_TINT = vec3(0.92, 0.98, 1.08);
    float k = uUnitScale;
    vec3 bg;
    if (uSceneOk == 1) {
        if (uAutoScale == 1) {
            float avg = dot(textureLod(uScene, vec2(0.5), uSceneMaxLod).rgb, LUMA);
            k = max(avg, 1e-12) / max(uSceneRefLum, 1e-6);
        }
        vec2 uv = clamp(ca.xy / ca.w * 0.5 + 0.5, 0.0, 1.0);
        bg = textureLod(uScene, uv, 4.0).rgb; // blurred scene behind the drop
    } else {
        bg = vec3(uSkyLum * 0.3 * k);
    }

    // --- Daylight. A raindrop is clear: it mostly shows what is behind it,
    // with a little sky refracted in. So in daylight rain is close to
    // invisible against the sky and only a faint texture against dark ground.
    // Snow is a white diffuse reflector.
    vec3 skyRad = uSkyLum * k * SKY_TINT;
    // Rain glow: drops also catch the diffuse light around them (city glow,
    // aircraft lights, sky), so they read as faint light streaks even at night.
    vec3 rainAmb = mix(bg, skyRad, 0.25) + skyRad * uRainGlow;
    vec3 snowAmb = skyRad * 0.8;
    vec3 col = mix(rainAmb, snowAmb, uSnow) * uAmbientGain;

    // --- Aircraft lights, in real units: illuminance = candela / distance^2,
    // radiance = illuminance x phase function (per steradian).
    vec3 toCam = -d / max(r, 1e-3);
    for (int i = 0; i < 4; ++i) {
        if (i >= uNumLights) break;
        vec3 lv = d - uLightPos[i].xyz;
        float ld = length(lv);
        vec3 l = lv / max(ld, 1e-3);
        float cone = smoothstep(uLightDir[i].w, uLightColor[i].w, dot(l, uLightDir[i].xyz));
        float c = dot(l, toCam);
        // Water drops send most light forward, away from the light. Only a
        // small glint comes back toward it (about 0.045 per steradian straight
        // back, as measured for rain), so rain lit from behind you is subtle.
        float phRain = 0.90 * hg(0.8, c) + 0.05 * hg(-0.6, c) + 0.05 / (4.0 * PI);
        // Snow: brighter, broader scattering.
        float phSnow = 2.5 * (0.5 * hg(0.5, c) + 0.5 / (4.0 * PI));
        float illum = uLightPos[i].w * cone / (ld * ld + 0.5);
        col += uLightColor[i].rgb * illum * mix(phRain, phSnow, uSnow) * k;
    }

    // Drops cover only a fraction of each pixel along their streak; within
    // that fraction they replace the background with their own light.
    // Drops that sweep across the view too fast are not registered by the eye
    // at all, which removes the long lines radiating from the centre (the
    // "warp" look) that nearby drops would otherwise draw at speed.
    float sweep = len / max(uStreakFade, 1.0);
    float amount = clamp(energy * fade / (1.0 + sweep * sweep), 0.0, 1.0);
    vColor = vec4(col * uBrightness * amount, amount);
    if (uDebugSolid == 1) {
        vColor = vec4(1.0);
        wpx = max(wpx, 2.0);
    } else if (amount < 1.0 / 1024.0) { cull(); return; }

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
    u_.brightness = loc("uBrightness");
    u_.ambientGain = loc("uAmbientGain");
    u_.streakFade = loc("uStreakFade");
    u_.streakDim = loc("uStreakDim");
    u_.rainGlow = loc("uRainGlow");
    u_.debugSolid = loc("uDebugSolid");
    u_.scene = loc("uScene");
    u_.sceneOk = loc("uSceneOk");
    u_.sceneMaxLod = loc("uSceneMaxLod");
    u_.autoScale = loc("uAutoScale");
    u_.unitScale = loc("uUnitScale");
    u_.skyLum = loc("uSkyLum");
    u_.sceneRefLum = loc("uSceneRefLum");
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

    GLenum err = xglGetError();
    if (err != GL_NO_ERROR) xppLog("OpenGL error 0x%x during setup", err);

    sceneOk_ = initSceneCapture();
    err = xglGetError();
    if (err != GL_NO_ERROR) {
        xppLog("OpenGL error 0x%x setting up scene capture", err);
        sceneOk_ = false;
    }
    if (!sceneOk_) xppLog("Scene brightness matching unavailable; using unit_scale instead");
    xppLog("Renderer ready");
    return true;
}

bool Renderer::initSceneCapture()
{
    GLint prevRead = 0, prevDraw = 0;
    xglGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
    xglGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDraw);

    XPLMGenerateTextureNumbers(&sceneTex_, 1);
    XPLMBindTexture2d(sceneTex_, 0);
    xglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, kSceneW, kSceneH, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
    xglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    xglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    xglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    xglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    xglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    xglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, kSceneLevels - 1);
    xglGenerateMipmap(GL_TEXTURE_2D); // allocate the mip chain
    XPLMBindTexture2d(0, 0);

    xglGenFramebuffers(1, &sceneFbo_);
    xglBindFramebuffer(GL_DRAW_FRAMEBUFFER, sceneFbo_);
    xglFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, static_cast<GLuint>(sceneTex_),
                            0);
    const GLenum status = xglCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);

    xglBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(prevDraw));
    xglBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(prevRead));

    if (status != GL_FRAMEBUFFER_COMPLETE) {
        xppLog("Scene capture framebuffer incomplete (0x%x)", status);
        return false;
    }
    return true;
}

bool Renderer::captureScene(const int vp[4])
{
    // Clear errors raised before us so we only see our own.
    for (int i = 0; i < 16 && xglGetError() != GL_NO_ERROR; ++i) {
    }

    GLint drawFb = 0, readFb = 0, samples = 0;
    xglGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFb);
    xglGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFb);
    xglGetIntegerv(GL_SAMPLES, &samples);
    const GLboolean scissorWasOn = xglIsEnabled(GL_SCISSOR_TEST);
    if (scissorWasOn) xglDisable(GL_SCISSOR_TEST); // blits honour the scissor

    xglBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(drawFb));

    if (!sceneLogged_) {
        sceneLogged_ = true;
        const GLenum att = drawFb == 0 ? GL_BACK_LEFT : GL_COLOR_ATTACHMENT0;
        GLint type = 0, bits = 0;
        xglGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, att, GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &type);
        xglGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, att, GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, &bits);
        const bool isFloat = type == GL_FLOAT;
        if (isFloat) {
            resolveFormat_ = bits >= 32 ? GL_RGBA32F : (bits == 11 ? GL_R11F_G11F_B10F : GL_RGBA16F);
        } else {
            resolveFormat_ = bits == 10 ? GL_RGB10_A2 : GL_RGBA8;
        }
        xppLog("Scene buffer: %s, %d bits red, %d samples, viewport %dx%d (%s)", isFloat ? "float" : "fixed point",
               bits, samples, vp[2], vp[3], isFloat ? "HDR" : "probably not HDR");
    }

    int sx0 = vp[0], sy0 = vp[1], sx1 = vp[0] + vp[2], sy1 = vp[1] + vp[3];
    if (samples > 0) {
        // A multisampled buffer must be resolved at full size before scaling.
        if (!resolveFbo_ || resolveW_ != vp[2] || resolveH_ != vp[3]) {
            if (!resolveTex_) XPLMGenerateTextureNumbers(&resolveTex_, 1);
            XPLMBindTexture2d(resolveTex_, 0);
            const GLenum fmt = resolveFormat_ == GL_R11F_G11F_B10F ? GL_RGB : GL_RGBA;
            xglTexImage2D(GL_TEXTURE_2D, 0, resolveFormat_, vp[2], vp[3], 0, fmt, GL_UNSIGNED_BYTE, nullptr);
            xglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            xglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            xglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            XPLMBindTexture2d(0, 0);
            if (!resolveFbo_) xglGenFramebuffers(1, &resolveFbo_);
            xglBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolveFbo_);
            xglFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                    static_cast<GLuint>(resolveTex_), 0);
            resolveW_ = vp[2];
            resolveH_ = vp[3];
        }
        xglBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolveFbo_);
        xglBlitFramebuffer(sx0, sy0, sx1, sy1, 0, 0, vp[2], vp[3], GL_COLOR_BUFFER_BIT, GL_NEAREST);
        xglBindFramebuffer(GL_READ_FRAMEBUFFER, resolveFbo_);
        sx0 = 0;
        sy0 = 0;
        sx1 = vp[2];
        sy1 = vp[3];
    }

    xglBindFramebuffer(GL_DRAW_FRAMEBUFFER, sceneFbo_);
    xglBlitFramebuffer(sx0, sy0, sx1, sy1, 0, 0, kSceneW, kSceneH, GL_COLOR_BUFFER_BIT, GL_LINEAR);

    xglBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(drawFb));
    xglBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(readFb));
    if (scissorWasOn) xglEnable(GL_SCISSOR_TEST);

    // Box-filter down to 1x1 so we get both a blurred background and the
    // frame's average brightness.
    XPLMBindTexture2d(sceneTex_, 0);
    xglGenerateMipmap(GL_TEXTURE_2D);

    const GLenum err = xglGetError();
    if (err != GL_NO_ERROR) {
        xppLog("OpenGL error 0x%x capturing the scene; brightness matching switched off", err);
        return false;
    }
    return true;
}

void Renderer::draw(const FrameState& f, const Params& p, SimState& sim)
{
    float mv[16], proj[16];
    int vp[4] = {0, 0, 0, 0};
    if (sim.modelview.getFloats(mv, 16) != 16 || sim.projection.getFloats(proj, 16) != 16) {
        logSkip(1, "the view matrix datarefs could not be read");
        return;
    }
    if (sim.viewport.getInts(vp, 4) != 4) {
        logSkip(2, "the viewport dataref could not be read");
        return;
    }
    // X-Plane gives the viewport as left, bottom, right, top; the code below
    // wants left, bottom, width, height.
    vp[2] -= vp[0];
    vp[3] -= vp[1];
    if (vp[2] <= 0 || vp[3] <= 0) {
        logSkip(3, "the viewport is empty");
        return;
    }
    const bool reverseZ = sim.reverseZ.get(0) != 0;
    const bool solid = p.debug_solid != 0;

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

    // Grab what X-Plane has drawn so far (before our state changes).
    const bool haveScene = sceneOk_ && captureScene(vp);
    if (sceneOk_ && !haveScene) sceneOk_ = false; // don't retry every frame

    // Sky luminance (cd/m2) of a uniform overcast sky giving skyLux.
    const float skyLum = f.skyLux / 3.14159265f;

    // --- GL state (restored at the end)
    GLint prevProgram = 0, prevVao = 0, prevBuf = 0;
    xglGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    xglGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    xglGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevBuf);
    const GLboolean cullWasOn = xglIsEnabled(GL_CULL_FACE);

    XPLMSetGraphicsState(0 /*fog*/, haveScene ? 1 : 0 /*tex units*/, 0 /*lighting*/, 0 /*alpha test*/,
                         1 /*blend*/, 1 /*depth test*/, 0 /*depth write*/);
    if (haveScene) XPLMBindTexture2d(sceneTex_, 0);
    xglDisable(GL_CULL_FACE);
    if (solid) xglDisable(GL_DEPTH_TEST); // test mode: draw on top of everything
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
    xglUniform1f(u_.brightness, p.brightness);
    xglUniform1f(u_.ambientGain, p.ambient_gain);
    xglUniform1f(u_.streakFade, p.streak_fade_px * (static_cast<float>(vp[3]) / 1080.0f));
    xglUniform1f(u_.streakDim, std::min(std::max(p.streak_dimming, 0.0f), 1.0f));
    xglUniform1f(u_.rainGlow, std::max(p.rain_glow, 0.0f));
    xglUniform1i(u_.debugSolid, solid ? 1 : 0);
    xglUniform1i(u_.scene, 0);
    xglUniform1i(u_.sceneOk, haveScene ? 1 : 0);
    xglUniform1f(u_.sceneMaxLod, static_cast<float>(kSceneLevels - 1));
    xglUniform1i(u_.autoScale, p.scene_match != 0 ? 1 : 0);
    xglUniform1f(u_.unitScale, p.unit_scale);
    xglUniform1f(u_.skyLum, skyLum);
    xglUniform1f(u_.sceneRefLum, std::max(p.scene_brightness, 0.01f) * skyLum);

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

    int drawn = 0;
    for (const Layer& L : layers) {
        const int count =
            static_cast<int>(std::min(std::max(L.count, 0.0f), static_cast<float>(kMaxPerLayer)) * f.precip);
        if (count <= 0) continue;
        drawn += count;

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
    if (haveScene) XPLMBindTexture2d(0, 0);
    xglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (cullWasOn) xglEnable(GL_CULL_FACE);
    if (solid) xglEnable(GL_DEPTH_TEST); // XPLMSetGraphicsState believes it is on
    xglBindVertexArray(static_cast<GLuint>(prevVao));
    xglBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevBuf));
    xglUseProgram(static_cast<GLuint>(prevProgram));

    const GLenum err = xglGetError();
    if (err != GL_NO_ERROR && glErrorsLogged_ < 5) {
        ++glErrorsLogged_;
        xppLog("OpenGL error 0x%x while drawing", err);
    }

    // One status line whenever what we draw changes noticeably, so Log.txt
    // shows whether drawing happens and with what inputs.
    const int state = (drawn > 0 ? 1 : 0) | (f.snowMix > 0.5f ? 2 : 0) | (haveScene ? 4 : 0) | (reverseZ ? 8 : 0) |
                      (solid ? 16 : 0);
    if (state != lastDrawState_) {
        lastDrawState_ = state;
        lastSkip_ = 0;
        xppLog("Drawing %d particles: precip %.2f, snow %.2f, viewport %d,%d %dx%d, reverse-Z %d, scene match %s, "
               "sky %.3g lux, %d lights, camera speed %.0f m/s%s",
               drawn, f.precip, f.snowMix, vp[0], vp[1], vp[2], vp[3], reverseZ ? 1 : 0, haveScene ? "on" : "off",
               f.skyLux, f.numLights,
               std::sqrt(f.cameraVel.x * f.cameraVel.x + f.cameraVel.y * f.cameraVel.y +
                         f.cameraVel.z * f.cameraVel.z),
               solid ? " [debug_solid]" : "");
    }
}

void Renderer::logSkip(int reason, const char* why)
{
    if (reason == lastSkip_) return;
    lastSkip_ = reason;
    lastDrawState_ = -1;
    xppLog("Not drawing: %s", why);
}
