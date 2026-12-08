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

    bool tried_ = false;
    bool ok_ = false;
    int glErrorsLogged_ = 0;

    GLuint program_ = 0;
    GLuint vao_ = 0;
    GLuint cornerVbo_ = 0;
    GLuint instanceVbo_ = 0;

    struct Uniforms {
        GLint mv, proj, viewport, phase, fall, box, fade, hole;
        GLint wind, camVel, fallSpeed, exposure, dropSize, time, snow, flutter;
        GLint numLights, lightPos, lightDir, lightColor, ambient, brightness, opacity;
    } u_ = {};
};
