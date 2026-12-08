#include "gl_loader.h"

#include "log.h"

#include <cstdint>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define XPP_DEFINE_GL(ret, name, params) ret(XPP_APIENTRY* xgl##name) params = nullptr;
XPP_GL_FUNCS(XPP_DEFINE_GL)
#undef XPP_DEFINE_GL

namespace {

#if defined(_WIN32)
typedef PROC(WINAPI* WglGetProcAddressFn)(LPCSTR);

void* lookup(const char* name)
{
    static HMODULE gl = GetModuleHandleA("opengl32.dll");
    static WglGetProcAddressFn wglGPA =
        gl ? reinterpret_cast<WglGetProcAddressFn>(GetProcAddress(gl, "wglGetProcAddress")) : nullptr;

    void* p = nullptr;
    if (wglGPA) {
        p = reinterpret_cast<void*>(wglGPA(name));
        // wglGetProcAddress can return these sentinel values on failure.
        const std::intptr_t v = reinterpret_cast<std::intptr_t>(p);
        if (v == 0 || v == 1 || v == 2 || v == 3 || v == -1) p = nullptr;
    }
    if (!p && gl) p = reinterpret_cast<void*>(GetProcAddress(gl, name)); // GL 1.1 core
    return p;
}
#else
typedef void* (*GlxGetProcAddressFn)(const unsigned char*);

void* lookup(const char* name)
{
    static void* lib = [] {
        void* h = dlopen("libGL.so.1", RTLD_LAZY | RTLD_NOLOAD);
        if (!h) h = dlopen("libGL.so.1", RTLD_LAZY);
        return h;
    }();
    static GlxGetProcAddressFn glx =
        lib ? reinterpret_cast<GlxGetProcAddressFn>(dlsym(lib, "glXGetProcAddressARB")) : nullptr;

    void* p = nullptr;
    if (glx) p = glx(reinterpret_cast<const unsigned char*>(name));
    if (!p && lib) p = dlsym(lib, name);
    if (!p) p = dlsym(RTLD_DEFAULT, name);
    return p;
}
#endif

} // namespace

bool xppLoadGL()
{
    bool ok = true;
#define XPP_LOAD_GL(ret, name, params)                                          \
    xgl##name = reinterpret_cast<ret(XPP_APIENTRY*) params>(lookup("gl" #name)); \
    if (!xgl##name) {                                                           \
        xppLog("OpenGL function missing: gl" #name);                            \
        ok = false;                                                             \
    }
    XPP_GL_FUNCS(XPP_LOAD_GL)
#undef XPP_LOAD_GL
    return ok;
}
