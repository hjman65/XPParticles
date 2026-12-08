// Draws precipitation particles inside X-Plane's Modern3D drawing phase.
#pragma once

#include "gl_loader.h"
#include "settings.h"
#include "sim_state.h"

class Renderer {
public:
    // Call from within a draw callback. Returns false if this GPU/context
    // cannot run the renderer (logged once; drawing is then skipped).
    bool ensureInit();
    void draw(const FrameState& f, const Params& p, SimState& sim);

    static const int kMaxPerLayer = 65536;

private:
    bool initGL();
    bool buildProgram();
    bool initSceneCapture();
    // Copies the frame X-Plane has drawn so far into a small, mipmapped
    // texture, so particles can match the scene's real brightness.
    bool captureScene(const int vp[4]);
    // Logs why a frame was skipped, once per change of reason.
    void logSkip(int reason, const char* why);

    int lastSkip_ = 0;
    int lastDrawState_ = -1;

    bool tried_ = false;
    bool ok_ = false;
    int glErrorsLogged_ = 0;

    // Scene capture
    static const int kSceneW = 1024, kSceneH = 512, kSceneLevels = 11; // 1024 -> 1
    bool sceneOk_ = false;
    bool sceneLogged_ = false;
    int sceneTex_ = 0;
    GLuint sceneFbo_ = 0;
    int resolveTex_ = 0;
    GLuint resolveFbo_ = 0;
    int resolveW_ = 0, resolveH_ = 0;
    GLint resolveFormat_ = 0;

    GLuint program_ = 0;
    GLuint vao_ = 0;
    GLuint cornerVbo_ = 0;
    GLuint instanceVbo_ = 0;

    struct Uniforms {
        GLint mv, proj, viewport, phase, fall, box, fade, hole;
        GLint wind, camVel, fallSpeed, exposure, dropSize, time, snow, flutter;
        GLint numLights, lightPos, lightDir, lightColor, brightness, ambientGain, streakFade, streakDim, rainGlow, debugSolid;
        GLint scene, sceneOk, sceneMaxLod, autoScale, unitScale, skyLum, sceneRefLum;
    } u_ = {};
};
