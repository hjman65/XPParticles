// Minimal OpenGL function loader.
//
// X-Plane gives plugins an OpenGL context (bridged onto Vulkan in X-Plane 12).
// On Windows opengl32.dll only exports GL 1.1, so every modern entry point has
// to be fetched at runtime. All functions are prefixed with "xgl" so they never
// collide with symbols from a system libGL loaded in the same process.
#pragma once

#include <cstddef>

#if defined(_WIN32)
#define XPP_APIENTRY __stdcall
#else
#define XPP_APIENTRY
#endif

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef char GLchar;
typedef unsigned char GLboolean;
typedef unsigned char GLubyte;
typedef std::ptrdiff_t GLsizeiptr;
typedef std::ptrdiff_t GLintptr;

#define GL_FALSE 0
#define GL_TRUE 1
#define GL_NO_ERROR 0
#define GL_FLOAT 0x1406
#define GL_TRIANGLE_STRIP 0x0005
#define GL_ZERO 0
#define GL_ONE 1
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_BLEND 0x0BE2
#define GL_CULL_FACE 0x0B44
#define GL_DEPTH_TEST 0x0B71
#define GL_LEQUAL 0x0203
#define GL_GEQUAL 0x0206
#define GL_ARRAY_BUFFER 0x8892
#define GL_STATIC_DRAW 0x88E4
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_CURRENT_PROGRAM 0x8B8D
#define GL_ARRAY_BUFFER_BINDING 0x8894
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#define GL_SCISSOR_TEST 0x0C11
#define GL_SAMPLES 0x80A9
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_TEXTURE_BASE_LEVEL 0x813C
#define GL_TEXTURE_MAX_LEVEL 0x813D
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_HALF_FLOAT 0x140B
#define GL_UNSIGNED_BYTE 0x1401
#define GL_RGBA8 0x8058
#define GL_RGB10_A2 0x8059
#define GL_RGBA16F 0x881A
#define GL_RGBA32F 0x8814
#define GL_R11F_G11F_B10F 0x8C3A
#define GL_UNSIGNED_NORMALIZED 0x8C17
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_FRAMEBUFFER 0x8D40
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_BACK_LEFT 0x0402
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE 0x8211
#define GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE 0x8212
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02

// X(return type, name without "gl", parameter list)
#define XPP_GL_FUNCS(X)                                                                  \
    X(void, Enable, (GLenum cap))                                                        \
    X(void, Disable, (GLenum cap))                                                       \
    X(GLboolean, IsEnabled, (GLenum cap))                                                \
    X(void, DepthFunc, (GLenum func))                                                    \
    X(void, DepthMask, (GLboolean flag))                                                 \
    X(void, BlendFunc, (GLenum s, GLenum d))                                             \
    X(void, BlendFuncSeparate, (GLenum sc, GLenum dc, GLenum sa, GLenum da))             \
    X(GLenum, GetError, (void))                                                          \
    X(void, GetIntegerv, (GLenum pname, GLint * data))                                   \
    X(const GLubyte*, GetString, (GLenum name))                                          \
    X(GLuint, CreateShader, (GLenum type))                                               \
    X(void, ShaderSource, (GLuint s, GLsizei n, const GLchar* const* str, const GLint* len)) \
    X(void, CompileShader, (GLuint s))                                                   \
    X(void, GetShaderiv, (GLuint s, GLenum pname, GLint * out))                          \
    X(void, GetShaderInfoLog, (GLuint s, GLsizei max, GLsizei * len, GLchar * log))      \
    X(void, DeleteShader, (GLuint s))                                                    \
    X(GLuint, CreateProgram, (void))                                                     \
    X(void, AttachShader, (GLuint p, GLuint s))                                          \
    X(void, BindAttribLocation, (GLuint p, GLuint idx, const GLchar* name))              \
    X(void, LinkProgram, (GLuint p))                                                     \
    X(void, GetProgramiv, (GLuint p, GLenum pname, GLint * out))                         \
    X(void, GetProgramInfoLog, (GLuint p, GLsizei max, GLsizei * len, GLchar * log))     \
    X(void, DeleteProgram, (GLuint p))                                                   \
    X(void, UseProgram, (GLuint p))                                                      \
    X(GLint, GetUniformLocation, (GLuint p, const GLchar* name))                         \
    X(void, Uniform1f, (GLint loc, GLfloat v))                                           \
    X(void, Uniform2f, (GLint loc, GLfloat a, GLfloat b))                                \
    X(void, Uniform3f, (GLint loc, GLfloat a, GLfloat b, GLfloat c))                     \
    X(void, Uniform1i, (GLint loc, GLint v))                                             \
    X(void, Uniform4fv, (GLint loc, GLsizei n, const GLfloat* v))                        \
    X(void, UniformMatrix4fv, (GLint loc, GLsizei n, GLboolean t, const GLfloat* v))     \
    X(void, GenBuffers, (GLsizei n, GLuint * out))                                       \
    X(void, DeleteBuffers, (GLsizei n, const GLuint* b))                                 \
    X(void, BindBuffer, (GLenum target, GLuint b))                                       \
    X(void, BufferData, (GLenum target, GLsizeiptr size, const void* data, GLenum usage)) \
    X(void, GenVertexArrays, (GLsizei n, GLuint * out))                                  \
    X(void, DeleteVertexArrays, (GLsizei n, const GLuint* a))                            \
    X(void, BindVertexArray, (GLuint a))                                                 \
    X(void, EnableVertexAttribArray, (GLuint idx))                                       \
    X(void, VertexAttribPointer, (GLuint idx, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void* ptr)) \
    X(void, VertexAttribDivisor, (GLuint idx, GLuint divisor))                           \
    X(void, DrawArraysInstanced, (GLenum mode, GLint first, GLsizei count, GLsizei instances)) \
    X(void, TexImage2D, (GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum fmt, GLenum type, const void* data)) \
    X(void, TexParameteri, (GLenum target, GLenum pname, GLint v))                       \
    X(void, GenerateMipmap, (GLenum target))                                             \
    X(void, GenFramebuffers, (GLsizei n, GLuint * out))                                  \
    X(void, BindFramebuffer, (GLenum target, GLuint fb))                                 \
    X(void, FramebufferTexture2D, (GLenum target, GLenum att, GLenum textarget, GLuint tex, GLint level)) \
    X(GLenum, CheckFramebufferStatus, (GLenum target))                                   \
    X(void, BlitFramebuffer, (GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter)) \
    X(void, GetFramebufferAttachmentParameteriv, (GLenum target, GLenum att, GLenum pname, GLint * out))

#define XPP_DECLARE_GL(ret, name, params) extern ret(XPP_APIENTRY* xgl##name) params;
XPP_GL_FUNCS(XPP_DECLARE_GL)
#undef XPP_DECLARE_GL

// Loads every function above from the current context. Must be called with
// X-Plane's GL context current (i.e. from inside a drawing callback).
// Returns false and logs the first missing function on failure.
bool xppLoadGL();
