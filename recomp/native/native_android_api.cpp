// Android platform APIs for native modules (UnityRecomp, phase 4): the imports a
// generic ARM64 Android library takes from the system's libEGL.so,
// libGLESv2/v3.so, libaaudio.so and liblog.so, implemented on Windows:
//
//   EGL     over WGL: one hidden window per surface; a pbuffer surface renders
//           into a framebuffer object the module binds as "framebuffer 0"
//   GLES    each function forwards to the desktop OpenGL function of the same
//           name (a 4.x compatibility context; "#version 300 es" shaders need
//           ARB_ES3_compatibility, reported by the driver)
//   AAudio  over waveOut, 16-bit PCM (float streams converted); muted unless
//           UNITYRECOMP_AUDIO_SAIDA=1, so tests do not play sound on the PC;
//           frames are counted when the device has consumed them (WHDR_DONE)
//   liblog  __android_log_* -> the module log
//
// Only names in this file are provided; anything else stays unbound (and is
// reported by name if called), as before. Nothing here fakes a device: the
// strings EGL/GL report are the host driver's.
#include "recomp_native_module.h"

#include <atomic>
#include <cinttypes>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <mmsystem.h>

#include "recomp_bridge.h"
#include "native_adapter.h"

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "winmm.lib")

namespace recomp
{
    namespace
    {
        using native::N;

        // ---- logging of what the module provides --------------------------------
        void Once(const char* what, const char* detail = "")
        {
            static std::mutex lock;
            static std::unordered_map<std::string, bool> seen;
            std::lock_guard<std::mutex> g(lock);
            std::string k = std::string(what) + detail;
            if (seen[k])
                return;
            seen[k] = true;
            NativeLog("android api: %s %s", what, detail);
        }

        // ===========================================================================
        // EGL over WGL
        // ===========================================================================
        constexpr int32_t EGL_SUCCESS = 0x3000, EGL_NOT_INITIALIZED = 0x3001, EGL_BAD_ATTRIBUTE = 0x3004,
                          EGL_BAD_CONFIG = 0x3005, EGL_BAD_CONTEXT = 0x3006, EGL_BAD_NATIVE_WINDOW = 0x300B,
                          EGL_BAD_SURFACE = 0x300D, EGL_BAD_ALLOC = 0x3003, EGL_NONE = 0x3038;

        thread_local int32_t t_eglError = EGL_SUCCESS;

        struct EglContext
        {
            HGLRC rc = nullptr;
            int version = 2;
        };

        struct EglSurface
        {
            int w = 0, h = 0;
            bool pbuffer = true;
            HWND hwnd = nullptr;
            HDC hdc = nullptr;
            bool ownWindow = true;
            unsigned fbo = 0, color = 0, depth = 0;
            EglContext* fboOwner = nullptr;
            uint64_t swaps = 0;
        };

        struct EglState
        {
            bool initialized = false;
            std::string vendor, version = "1.4 UnityRecomp (WGL)", extensions = "EGL_KHR_create_context",
                                 apis = "OpenGL_ES";
        };

        EglState g_egl;
        thread_local EglContext* t_ctx = nullptr;
        thread_local EglSurface* t_draw = nullptr;
        void* const kDisplay = reinterpret_cast<void*>(uintptr_t(1));
        void* const kConfig = reinterpret_cast<void*>(uintptr_t(1));

        const wchar_t* WindowClass()
        {
            static const wchar_t* name = [] {
                WNDCLASSW wc{};
                wc.style = CS_OWNDC;
                wc.lpfnWndProc = DefWindowProcW;
                wc.hInstance = GetModuleHandleW(nullptr);
                wc.lpszClassName = L"UnityRecompEglSurface";
                RegisterClassW(&wc);
                return L"UnityRecompEglSurface";
            }();
            return name;
        }

        bool SetFormat(HDC dc)
        {
            PIXELFORMATDESCRIPTOR pfd{};
            pfd.nSize = sizeof pfd;
            pfd.nVersion = 1;
            pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
            pfd.iPixelType = PFD_TYPE_RGBA;
            pfd.cColorBits = 32;
            pfd.cAlphaBits = 8;
            pfd.cDepthBits = 24;
            pfd.cStencilBits = 8;
            int f = ChoosePixelFormat(dc, &pfd);
            return f && SetPixelFormat(dc, f, &pfd);
        }

        HWND HiddenWindow(int w, int h)
        {
            RECT r{ 0, 0, w > 0 ? w : 1, h > 0 ? h : 1 };
            AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
            return CreateWindowExW(0, WindowClass(), L"UnityRecomp EGL", WS_OVERLAPPEDWINDOW, 0, 0, r.right - r.left,
                                   r.bottom - r.top, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        }

        void* GlProc(const char* name)
        {
            void* p = reinterpret_cast<void*>(wglGetProcAddress(name));
            uintptr_t v = reinterpret_cast<uintptr_t>(p);
            if (v == 0 || v == 1 || v == 2 || v == 3 || v == uintptr_t(-1))
                p = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"opengl32.dll"), name));
            return p;
        }

        // framebuffer objects of pbuffer surfaces (desktop GL 3.0+ functions)
        struct FboFns
        {
            void(APIENTRY* GenFramebuffers)(int, unsigned*) = nullptr;
            void(APIENTRY* BindFramebuffer)(unsigned, unsigned) = nullptr;
            void(APIENTRY* GenRenderbuffers)(int, unsigned*) = nullptr;
            void(APIENTRY* BindRenderbuffer)(unsigned, unsigned) = nullptr;
            void(APIENTRY* RenderbufferStorage)(unsigned, unsigned, int, int) = nullptr;
            void(APIENTRY* FramebufferRenderbuffer)(unsigned, unsigned, unsigned, unsigned) = nullptr;
            unsigned(APIENTRY* CheckFramebufferStatus)(unsigned) = nullptr;
            void Load()
            {
                if (GenFramebuffers)
                    return;
                *reinterpret_cast<void**>(&GenFramebuffers) = GlProc("glGenFramebuffers");
                *reinterpret_cast<void**>(&BindFramebuffer) = GlProc("glBindFramebuffer");
                *reinterpret_cast<void**>(&GenRenderbuffers) = GlProc("glGenRenderbuffers");
                *reinterpret_cast<void**>(&BindRenderbuffer) = GlProc("glBindRenderbuffer");
                *reinterpret_cast<void**>(&RenderbufferStorage) = GlProc("glRenderbufferStorage");
                *reinterpret_cast<void**>(&FramebufferRenderbuffer) = GlProc("glFramebufferRenderbuffer");
                *reinterpret_cast<void**>(&CheckFramebufferStatus) = GlProc("glCheckFramebufferStatus");
            }
        };
        thread_local FboFns t_fbo;

        unsigned DefaultFramebuffer()
        {
            return t_draw && t_draw->pbuffer ? t_draw->fbo : 0;
        }

        void* EglGetDisplay(uint64_t) { return kDisplay; }

        uint32_t EglInitialize(void* d, int32_t* major, int32_t* minor)
        {
            if (d != kDisplay)
                return t_eglError = 0x3008, 0;  // EGL_BAD_DISPLAY
            g_egl.initialized = true;
            if (major)
                *major = 1;
            if (minor)
                *minor = 4;
            t_eglError = EGL_SUCCESS;
            Once("eglInitialize", "(EGL 1.4 sobre WGL)");
            return 1;
        }

        uint32_t EglTerminate(void*) { g_egl.initialized = false; return 1; }
        uint32_t EglBindApi(uint32_t api) { return api == 0x30A0 ? 1 : (t_eglError = EGL_BAD_ATTRIBUTE, 0); }  // OPENGL_ES_API
        uint32_t EglSwapInterval(void*, int32_t) { return 1; }

        int32_t ConfigAttrib(int32_t a)
        {
            switch (a)
            {
            case 0x3020: return 32;      // BUFFER_SIZE
            case 0x3021: case 0x3022: case 0x3023: case 0x3024: return 8;  // ALPHA BLUE GREEN RED
            case 0x3025: return 24;      // DEPTH
            case 0x3026: return 8;       // STENCIL
            case 0x3028: return 1;       // CONFIG_ID
            case 0x3031: return 0;       // SAMPLES
            case 0x3032: return 0;       // SAMPLE_BUFFERS
            case 0x3033: return 0x1 | 0x4;  // SURFACE_TYPE: PBUFFER | WINDOW
            case 0x3040: return 0x4 | 0x40;  // RENDERABLE_TYPE: ES2 | ES3
            case 0x3042: return 0x4 | 0x40;  // CONFORMANT
            case 0x302E: return 1;       // NATIVE_VISUAL_ID (WINDOW_FORMAT_RGBA_8888)
            case 0x3027: return 0x3038;  // CONFIG_CAVEAT: NONE
            default: return -1;
            }
        }

        uint32_t EglChooseConfig(void*, const int32_t* attribs, void** configs, int32_t size, int32_t* num)
        {
            // the one configuration (RGBA8 D24 S8) matches unless an attribute asks for more
            bool ok = true;
            for (const int32_t* a = attribs; a && *a != EGL_NONE; a += 2)
            {
                int32_t have = ConfigAttrib(a[0]);
                if (a[0] == 0x3033 || a[0] == 0x3040 || a[0] == 0x3042)
                    ok = ok && ((have & a[1]) == a[1]);
                else if (have >= 0 && a[1] != -1 && a[0] != 0x3028 && a[0] != 0x302E && a[0] != 0x3027)
                    ok = ok && a[1] <= have;
            }
            if (num)
                *num = ok ? 1 : 0;
            if (ok && configs && size > 0)
                configs[0] = kConfig;
            return 1;
        }

        uint32_t EglGetConfigs(void*, void** configs, int32_t size, int32_t* num)
        {
            if (num)
                *num = 1;
            if (configs && size > 0)
                configs[0] = kConfig;
            return 1;
        }

        uint32_t EglGetConfigAttrib(void*, void*, int32_t a, int32_t* v)
        {
            int32_t r = ConfigAttrib(a);
            if (r < 0)
                return t_eglError = EGL_BAD_ATTRIBUTE, 0;
            *v = r;
            return 1;
        }

        void* EglCreatePbufferSurface(void*, void* cfg, const int32_t* attribs)
        {
            if (cfg != kConfig)
                return t_eglError = EGL_BAD_CONFIG, nullptr;
            auto* s = new EglSurface;
            for (const int32_t* a = attribs; a && *a != EGL_NONE; a += 2)
            {
                if (a[0] == 0x3057) s->w = a[1];       // WIDTH
                else if (a[0] == 0x3056) s->h = a[1];  // HEIGHT
            }
            s->hwnd = HiddenWindow(s->w, s->h);
            s->hdc = s->hwnd ? GetDC(s->hwnd) : nullptr;
            if (!s->hdc || !SetFormat(s->hdc))
            {
                delete s;
                return t_eglError = EGL_BAD_ALLOC, nullptr;
            }
            t_eglError = EGL_SUCCESS;
            return s;
        }

        void* EglCreateWindowSurface(void*, void* cfg, uint64_t window, const int32_t*)
        {
            // an ANativeWindow is not a host window: only an HWND handed in by
            // the host (tests) can back a window surface
            HWND h = reinterpret_cast<HWND>(window);
            if (cfg != kConfig)
                return t_eglError = EGL_BAD_CONFIG, nullptr;
            if (!IsWindow(h))
            {
                Once("eglCreateWindowSurface", "(janela não é um HWND do host: EGL_BAD_NATIVE_WINDOW)");
                return t_eglError = EGL_BAD_NATIVE_WINDOW, nullptr;
            }
            auto* s = new EglSurface;
            s->pbuffer = false;
            s->ownWindow = false;
            s->hwnd = h;
            s->hdc = GetDC(h);
            RECT r{};
            GetClientRect(h, &r);
            s->w = r.right;
            s->h = r.bottom;
            if (!SetFormat(s->hdc))
            {
                delete s;
                return t_eglError = EGL_BAD_NATIVE_WINDOW, nullptr;
            }
            return s;
        }

        void* EglCreateContext(void*, void* cfg, void* share, const int32_t* attribs)
        {
            if (cfg != kConfig)
                return t_eglError = EGL_BAD_CONFIG, nullptr;
            int version = 1;
            for (const int32_t* a = attribs; a && *a != EGL_NONE; a += 2)
                if (a[0] == 0x3098)  // CONTEXT_CLIENT_VERSION
                    version = a[1];
            HWND w = HiddenWindow(1, 1);
            HDC dc = GetDC(w);
            if (!SetFormat(dc))
                return t_eglError = EGL_BAD_ALLOC, nullptr;
            HGLRC legacy = wglCreateContext(dc);
            wglMakeCurrent(dc, legacy);
            using CreateAttribs = HGLRC(WINAPI*)(HDC, HGLRC, const int*);
            auto create = reinterpret_cast<CreateAttribs>(wglGetProcAddress("wglCreateContextAttribsARB"));
            HGLRC rc = nullptr;
            HGLRC shareRc = share ? static_cast<EglContext*>(share)->rc : nullptr;
            if (create)
            {
                static const int versions[][2] = { { 4, 6 }, { 4, 5 }, { 4, 3 }, { 3, 3 } };
                for (auto& v : versions)
                {
                    // compatibility profile: GLES 2/3 allow client-side vertex arrays
                    const int at[] = { 0x2091, v[0], 0x2092, v[1], 0x9126, 0x2, 0 };
                    if ((rc = create(dc, shareRc, at)))
                        break;
                }
            }
            wglMakeCurrent(nullptr, nullptr);
            if (rc)
                wglDeleteContext(legacy);
            else
                rc = legacy;
            ReleaseDC(w, dc);
            DestroyWindow(w);
            auto* c = new EglContext;
            c->rc = rc;
            c->version = version;
            t_eglError = EGL_SUCCESS;
            return c;
        }

        uint32_t EglMakeCurrent(void*, void* draw, void* read, void* ctx)
        {
            auto* s = static_cast<EglSurface*>(draw);
            auto* c = static_cast<EglContext*>(ctx);
            if (!c)
            {
                wglMakeCurrent(nullptr, nullptr);
                t_ctx = nullptr;
                t_draw = nullptr;
                return 1;
            }
            if (!s)
                return t_eglError = EGL_BAD_SURFACE, 0;
            if (!wglMakeCurrent(s->hdc, c->rc))
                return t_eglError = EGL_BAD_CONTEXT, 0;
            t_ctx = c;
            t_draw = s;
            if (s->pbuffer && s->fboOwner != c)
            {
                t_fbo.Load();
                if (!t_fbo.GenFramebuffers)
                    return t_eglError = EGL_BAD_ALLOC, 0;
                t_fbo.GenFramebuffers(1, &s->fbo);
                t_fbo.BindFramebuffer(0x8D40, s->fbo);
                t_fbo.GenRenderbuffers(1, &s->color);
                t_fbo.BindRenderbuffer(0x8D41, s->color);
                t_fbo.RenderbufferStorage(0x8D41, 0x8058, s->w, s->h);  // RGBA8
                t_fbo.FramebufferRenderbuffer(0x8D40, 0x8CE0, 0x8D41, s->color);
                t_fbo.GenRenderbuffers(1, &s->depth);
                t_fbo.BindRenderbuffer(0x8D41, s->depth);
                t_fbo.RenderbufferStorage(0x8D41, 0x88F0, s->w, s->h);  // DEPTH24_STENCIL8
                t_fbo.FramebufferRenderbuffer(0x8D40, 0x821A, 0x8D41, s->depth);
                s->fboOwner = c;
                if (t_fbo.CheckFramebufferStatus(0x8D40) != 0x8CD5)
                    return t_eglError = EGL_BAD_ALLOC, 0;
            }
            if (s->pbuffer)
                t_fbo.BindFramebuffer(0x8D40, s->fbo);
            if (g_egl.vendor.empty())
            {
                const char* v = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
                const char* r = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
                const char* ver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
                g_egl.vendor = v ? v : "?";
                NativeLog("android api: contexto GL do host: %s / %s / %s", v ? v : "?", r ? r : "?", ver ? ver : "?");
            }
            (void)read;
            return 1;
        }

        uint32_t EglSwapBuffers(void*, void* surface)
        {
            auto* s = static_cast<EglSurface*>(surface);
            if (!s)
                return t_eglError = EGL_BAD_SURFACE, 0;
            s->swaps++;
            if (s->pbuffer)
                glFlush();
            else
                SwapBuffers(s->hdc);
            return 1;
        }

        uint32_t EglQuerySurface(void*, void* surface, int32_t a, int32_t* v)
        {
            auto* s = static_cast<EglSurface*>(surface);
            if (!s)
                return t_eglError = EGL_BAD_SURFACE, 0;
            if (a == 0x3057) *v = s->w;
            else if (a == 0x3056) *v = s->h;
            else if (a == 0x3028) *v = 1;
            else return t_eglError = EGL_BAD_ATTRIBUTE, 0;
            return 1;
        }

        uint32_t EglDestroySurface(void*, void* surface)
        {
            auto* s = static_cast<EglSurface*>(surface);
            if (!s)
                return 0;
            if (t_draw == s)
                t_draw = nullptr;
            if (s->ownWindow && s->hwnd)
            {
                ReleaseDC(s->hwnd, s->hdc);
                DestroyWindow(s->hwnd);
            }
            delete s;
            return 1;
        }

        uint32_t EglDestroyContext(void*, void* ctx)
        {
            auto* c = static_cast<EglContext*>(ctx);
            if (!c)
                return 0;
            if (t_ctx == c)
            {
                wglMakeCurrent(nullptr, nullptr);
                t_ctx = nullptr;
            }
            wglDeleteContext(c->rc);
            delete c;
            return 1;
        }

        int32_t EglGetError()
        {
            int32_t e = t_eglError;
            t_eglError = EGL_SUCCESS;
            return e;
        }

        const char* EglQueryString(void*, int32_t name)
        {
            switch (name)
            {
            case 0x3053: return g_egl.vendor.empty() ? "UnityRecomp" : g_egl.vendor.c_str();
            case 0x3054: return g_egl.version.c_str();
            case 0x3055: return g_egl.extensions.c_str();
            case 0x308D: return g_egl.apis.c_str();
            default: return nullptr;
            }
        }

        void* EglGetCurrentContext() { return t_ctx; }
        void* EglGetCurrentSurface(int32_t) { return t_draw; }
        void* EglGetCurrentDisplay() { return t_ctx ? kDisplay : nullptr; }

        void* EglGetProcAddress(const char* name)
        {
            // a host GL pointer: callable by the guest only for integer-only signatures
            Once("eglGetProcAddress", name);
            return GlProc(name);
        }

        // ===========================================================================
        // GLES -> desktop OpenGL (same names)
        // ===========================================================================
        using GLenum = uint32_t;
        using GLuint = uint32_t;
        using GLint = int32_t;
        using GLsizei = int32_t;
        using GLfloat = float;
        using GLboolean = uint8_t;
        using GLbitfield = uint32_t;
        using GLintptr = int64_t;
        using GLsizeiptr = int64_t;

        template <typename F>
        F Proc(F& slot, const char* name)
        {
            if (!slot)
            {
                *reinterpret_cast<void**>(&slot) = GlProc(name);
                if (!slot)
                    Once("função GL ausente no driver:", name);
            }
            return slot;
        }

#define GLV(name, params, args)                                         \
    void Gl_##name params                                               \
    {                                                                   \
        static void(APIENTRY * p) params = nullptr;                     \
        if (auto target = Proc(p, "gl" #name))                          \
            target args;                                                \
    }
#define GLR(ret, name, params, args)                                    \
    ret Gl_##name params                                                \
    {                                                                   \
        static ret(APIENTRY * p) params = nullptr;                      \
        if (auto target = Proc(p, "gl" #name))                          \
            return target args;                                         \
        return {};                                                      \
    }

        GLV(ActiveTexture, (GLenum a), (a))
        GLV(AttachShader, (GLuint a, GLuint b), (a, b))
        GLV(BindAttribLocation, (GLuint a, GLuint b, const char* c), (a, b, c))
        GLV(BindBuffer, (GLenum a, GLuint b), (a, b))
        GLV(BindTexture, (GLenum a, GLuint b), (a, b))
        GLV(BindRenderbuffer, (GLenum a, GLuint b), (a, b))
        GLV(BindVertexArray, (GLuint a), (a))
        GLV(BlendColor, (GLfloat a, GLfloat b, GLfloat c, GLfloat d), (a, b, c, d))
        GLV(BlendEquation, (GLenum a), (a))
        GLV(BlendEquationSeparate, (GLenum a, GLenum b), (a, b))
        GLV(BlendFunc, (GLenum a, GLenum b), (a, b))
        GLV(BlendFuncSeparate, (GLenum a, GLenum b, GLenum c, GLenum d), (a, b, c, d))
        GLV(BufferData, (GLenum a, GLsizeiptr b, const void* c, GLenum d), (a, b, c, d))
        GLV(BufferSubData, (GLenum a, GLintptr b, GLsizeiptr c, const void* d), (a, b, c, d))
        GLR(GLenum, CheckFramebufferStatus, (GLenum a), (a))
        GLV(Clear, (GLbitfield a), (a))
        GLV(ClearColor, (GLfloat a, GLfloat b, GLfloat c, GLfloat d), (a, b, c, d))
        GLV(ClearDepthf, (GLfloat a), (a))
        GLV(ClearStencil, (GLint a), (a))
        GLV(ColorMask, (GLboolean a, GLboolean b, GLboolean c, GLboolean d), (a, b, c, d))
        GLV(CompileShader, (GLuint a), (a))
        GLR(GLuint, CreateProgram, (), ())
        GLR(GLuint, CreateShader, (GLenum a), (a))
        GLV(CullFace, (GLenum a), (a))
        GLV(DeleteBuffers, (GLsizei a, const GLuint* b), (a, b))
        GLV(DeleteFramebuffers, (GLsizei a, const GLuint* b), (a, b))
        GLV(DeleteProgram, (GLuint a), (a))
        GLV(DeleteRenderbuffers, (GLsizei a, const GLuint* b), (a, b))
        GLV(DeleteShader, (GLuint a), (a))
        GLV(DeleteTextures, (GLsizei a, const GLuint* b), (a, b))
        GLV(DeleteVertexArrays, (GLsizei a, const GLuint* b), (a, b))
        GLV(DepthFunc, (GLenum a), (a))
        GLV(DepthMask, (GLboolean a), (a))
        GLV(DepthRangef, (GLfloat a, GLfloat b), (a, b))
        GLV(DetachShader, (GLuint a, GLuint b), (a, b))
        GLV(Disable, (GLenum a), (a))
        GLV(DisableVertexAttribArray, (GLuint a), (a))
        GLV(DrawArrays, (GLenum a, GLint b, GLsizei c), (a, b, c))
        GLV(DrawBuffers, (GLsizei a, const GLenum* b), (a, b))
        GLV(DrawElements, (GLenum a, GLsizei b, GLenum c, const void* d), (a, b, c, d))
        GLV(Enable, (GLenum a), (a))
        GLV(EnableVertexAttribArray, (GLuint a), (a))
        GLV(Finish, (), ())
        GLV(Flush, (), ())
        GLV(FramebufferRenderbuffer, (GLenum a, GLenum b, GLenum c, GLuint d), (a, b, c, d))
        GLV(FramebufferTexture2D, (GLenum a, GLenum b, GLenum c, GLuint d, GLint e), (a, b, c, d, e))
        GLV(FrontFace, (GLenum a), (a))
        GLV(GenBuffers, (GLsizei a, GLuint* b), (a, b))
        GLV(GenFramebuffers, (GLsizei a, GLuint* b), (a, b))
        GLV(GenRenderbuffers, (GLsizei a, GLuint* b), (a, b))
        GLV(GenTextures, (GLsizei a, GLuint* b), (a, b))
        GLV(GenVertexArrays, (GLsizei a, GLuint* b), (a, b))
        GLV(GenerateMipmap, (GLenum a), (a))
        GLR(GLint, GetAttribLocation, (GLuint a, const char* b), (a, b))
        GLV(GetBooleanv, (GLenum a, GLboolean* b), (a, b))
        GLR(GLenum, GetError, (), ())
        GLV(GetFloatv, (GLenum a, GLfloat* b), (a, b))
        GLV(GetProgramInfoLog, (GLuint a, GLsizei b, GLsizei* c, char* d), (a, b, c, d))
        GLV(GetProgramiv, (GLuint a, GLenum b, GLint* c), (a, b, c))
        GLV(GetShaderInfoLog, (GLuint a, GLsizei b, GLsizei* c, char* d), (a, b, c, d))
        GLV(GetShaderiv, (GLuint a, GLenum b, GLint* c), (a, b, c))
        GLR(const uint8_t*, GetString, (GLenum a), (a))
        GLR(const uint8_t*, GetStringi, (GLenum a, GLuint b), (a, b))
        GLR(GLint, GetUniformLocation, (GLuint a, const char* b), (a, b))
        GLR(GLboolean, IsEnabled, (GLenum a), (a))
        GLV(LineWidth, (GLfloat a), (a))
        GLV(LinkProgram, (GLuint a), (a))
        GLR(void*, MapBufferRange, (GLenum a, GLintptr b, GLsizeiptr c, GLbitfield d), (a, b, c, d))
        GLV(PixelStorei, (GLenum a, GLint b), (a, b))
        GLV(PolygonOffset, (GLfloat a, GLfloat b), (a, b))
        GLV(ReadPixels, (GLint a, GLint b, GLsizei c, GLsizei d, GLenum e, GLenum f, void* g), (a, b, c, d, e, f, g))
        GLV(RenderbufferStorage, (GLenum a, GLenum b, GLsizei c, GLsizei d), (a, b, c, d))
        GLV(Scissor, (GLint a, GLint b, GLsizei c, GLsizei d), (a, b, c, d))
        GLV(ShaderSource, (GLuint a, GLsizei b, const char* const* c, const GLint* d), (a, b, c, d))
        GLV(StencilFunc, (GLenum a, GLint b, GLuint c), (a, b, c))
        GLV(StencilMask, (GLuint a), (a))
        GLV(StencilOp, (GLenum a, GLenum b, GLenum c), (a, b, c))
        GLV(TexParameterf, (GLenum a, GLenum b, GLfloat c), (a, b, c))
        GLV(TexParameteri, (GLenum a, GLenum b, GLint c), (a, b, c))
        GLV(Uniform1f, (GLint a, GLfloat b), (a, b))
        GLV(Uniform1fv, (GLint a, GLsizei b, const GLfloat* c), (a, b, c))
        GLV(Uniform1i, (GLint a, GLint b), (a, b))
        GLV(Uniform2f, (GLint a, GLfloat b, GLfloat c), (a, b, c))
        GLV(Uniform3f, (GLint a, GLfloat b, GLfloat c, GLfloat d), (a, b, c, d))
        GLV(Uniform4f, (GLint a, GLfloat b, GLfloat c, GLfloat d, GLfloat e), (a, b, c, d, e))
        GLV(Uniform4fv, (GLint a, GLsizei b, const GLfloat* c), (a, b, c))
        GLV(UniformMatrix4fv, (GLint a, GLsizei b, GLboolean c, const GLfloat* d), (a, b, c, d))
        GLR(GLboolean, UnmapBuffer, (GLenum a), (a))
        GLV(UseProgram, (GLuint a), (a))
        GLV(VertexAttrib4f, (GLuint a, GLfloat b, GLfloat c, GLfloat d, GLfloat e), (a, b, c, d, e))
        GLV(VertexAttribPointer, (GLuint a, GLint b, GLenum c, GLboolean d, GLsizei e, const void* f), (a, b, c, d, e, f))
        GLV(Viewport, (GLint a, GLint b, GLsizei c, GLsizei d), (a, b, c, d))
#undef GLV
#undef GLR

        // framebuffer 0 of a pbuffer surface is the surface's FBO
        void Gl_BindFramebuffer(GLenum target, GLuint fb)
        {
            static void(APIENTRY * p)(GLenum, GLuint) = nullptr;
            if (auto f = Proc(p, "glBindFramebuffer"))
                f(target, fb ? fb : DefaultFramebuffer());
        }

        void Gl_GetIntegerv(GLenum name, GLint* v)
        {
            static void(APIENTRY * p)(GLenum, GLint*) = nullptr;
            if (auto f = Proc(p, "glGetIntegerv"))
            {
                f(name, v);
                // the surface's FBO reads back as 0 (GL_FRAMEBUFFER_BINDING, DRAW/READ)
                if ((name == 0x8CA6 || name == 0x8CAA) && v && GLuint(*v) == DefaultFramebuffer())
                    *v = 0;
            }
        }

        // 9 parameters: the 9th is on the guest stack (AAPCS64)
        void Gl_TexImage2D_raw(Ctx& c)
        {
            static void(APIENTRY * p)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*) = nullptr;
            native::Enter(c);
            if (auto f = Proc(p, "glTexImage2D"))
                f(GLenum(c.x[0]), GLint(c.x[1]), GLint(c.x[2]), GLsizei(c.x[3]), GLsizei(c.x[4]), GLint(c.x[5]),
                  GLenum(c.x[6]), GLenum(c.x[7]), reinterpret_cast<const void*>(Load<uint64_t>(c.sp)));
        }

        void Gl_TexSubImage2D_raw(Ctx& c)
        {
            static void(APIENTRY * p)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*) = nullptr;
            native::Enter(c);
            if (auto f = Proc(p, "glTexSubImage2D"))
                f(GLenum(c.x[0]), GLint(c.x[1]), GLint(c.x[2]), GLint(c.x[3]), GLsizei(c.x[4]), GLsizei(c.x[5]),
                  GLenum(c.x[6]), GLenum(c.x[7]), reinterpret_cast<const void*>(Load<uint64_t>(c.sp)));
        }

        // ===========================================================================
        // AAudio over waveOut
        // ===========================================================================
        constexpr int32_t AAUDIO_OK = 0, AAUDIO_ERROR_ILLEGAL_ARGUMENT = -898, AAUDIO_ERROR_INVALID_STATE = -895,
                          AAUDIO_ERROR_UNAVAILABLE = -889, AAUDIO_ERROR_TIMEOUT = -885;
        constexpr int32_t ST_OPEN = 2, ST_STARTED = 4, ST_PAUSED = 6, ST_STOPPED = 10, ST_CLOSED = 12;

        struct AaBuilder
        {
            int32_t rate = 48000, channels = 2, format = 1, perf = 10, sharing = 1, direction = 0, capacity = 0;
            uint64_t callback = 0, user = 0, errorCallback = 0, errorUser = 0;
        };

        struct AaStream
        {
            AaBuilder cfg;
            HWAVEOUT wo = nullptr;
            HANDLE ev = nullptr;
            static constexpr int kBuffers = 4;
            WAVEHDR hdr[kBuffers]{};
            std::vector<int16_t> data[kBuffers];
            int framesPerBuffer = 0;
            std::atomic<int32_t> state{ ST_OPEN };
            std::atomic<int64_t> written{ 0 }, played{ 0 };
            std::thread cbThread;
            std::atomic<bool> cbRun{ false };
            std::mutex lock;
        };

        int32_t AaCreateBuilder(AaBuilder** out)
        {
            *out = new AaBuilder;
            Once("AAudio_createStreamBuilder", "(waveOut; mudo salvo UNITYRECOMP_AUDIO_SAIDA=1)");
            return AAUDIO_OK;
        }
        void AaSetRate(AaBuilder* b, int32_t v) { b->rate = v; }
        void AaSetChannels(AaBuilder* b, int32_t v) { b->channels = v; }
        void AaSetFormat(AaBuilder* b, int32_t v) { b->format = v; }
        void AaSetPerf(AaBuilder* b, int32_t v) { b->perf = v; }
        void AaSetSharing(AaBuilder* b, int32_t v) { b->sharing = v; }
        void AaSetDirection(AaBuilder* b, int32_t v) { b->direction = v; }
        void AaSetCapacity(AaBuilder* b, int32_t v) { b->capacity = v; }
        void AaSetCallback(AaBuilder* b, uint64_t cb, uint64_t user) { b->callback = cb; b->user = user; }
        void AaSetErrorCallback(AaBuilder* b, uint64_t cb, uint64_t user) { b->errorCallback = cb; b->errorUser = user; }
        int32_t AaDeleteBuilder(AaBuilder* b) { delete b; return AAUDIO_OK; }

        int32_t AaOpen(AaBuilder* b, AaStream** out)
        {
            if (b->direction != 0)
                return AAUDIO_ERROR_UNAVAILABLE;  // input (recording) is not provided
            if (b->format != 1 && b->format != 2)
                return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
            if (b->rate <= 0)
                b->rate = 48000;
            if (b->channels <= 0)
                b->channels = 2;
            auto* s = new AaStream;
            s->cfg = *b;
            WAVEFORMATEX wf{};
            wf.wFormatTag = WAVE_FORMAT_PCM;
            wf.nChannels = WORD(b->channels);
            wf.nSamplesPerSec = DWORD(b->rate);
            wf.wBitsPerSample = 16;
            wf.nBlockAlign = WORD(2 * b->channels);
            wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;
            s->ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (waveOutOpen(&s->wo, WAVE_MAPPER, &wf, reinterpret_cast<DWORD_PTR>(s->ev), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR)
            {
                CloseHandle(s->ev);
                delete s;
                return AAUDIO_ERROR_UNAVAILABLE;
            }
            const char* out_ = getenv("UNITYRECOMP_AUDIO_SAIDA");
            if (!(out_ && *out_ == '1'))
                waveOutSetVolume(s->wo, 0);
            s->framesPerBuffer = b->rate / 50;  // 20 ms
            for (int i = 0; i < AaStream::kBuffers; i++)
            {
                s->data[i].assign(size_t(s->framesPerBuffer) * size_t(b->channels), 0);
                s->hdr[i].lpData = reinterpret_cast<LPSTR>(s->data[i].data());
                s->hdr[i].dwFlags = WHDR_DONE;  // free
            }
            *out = s;
            return AAUDIO_OK;
        }

        // copies frames into free waveOut buffers; returns frames accepted
        int64_t AaQueue(AaStream* s, const void* buf, int64_t frames, int64_t timeoutNs)
        {
            const int ch = s->cfg.channels;
            int64_t done = 0;
            ULONGLONG deadline = GetTickCount64() + ULONGLONG(timeoutNs / 1000000);
            while (done < frames)
            {
                int free_ = -1;
                for (int i = 0; i < AaStream::kBuffers; i++)
                {
                    WAVEHDR& h = s->hdr[i];
                    if (h.dwFlags & WHDR_DONE)
                    {
                        if (h.dwFlags & WHDR_PREPARED)
                        {
                            s->played += int64_t(h.dwBufferLength / (2 * ch));
                            waveOutUnprepareHeader(s->wo, &h, sizeof h);
                        }
                        h.dwFlags = WHDR_DONE;
                        free_ = i;
                        break;
                    }
                }
                if (free_ < 0)
                {
                    if (timeoutNs <= 0 || GetTickCount64() >= deadline)
                        break;
                    WaitForSingleObject(s->ev, 20);
                    continue;
                }
                int64_t n = std::min<int64_t>(frames - done, s->framesPerBuffer);
                int16_t* dst = s->data[free_].data();
                if (s->cfg.format == 2)
                {
                    const float* src = static_cast<const float*>(buf) + done * ch;
                    for (int64_t k = 0; k < n * ch; k++)
                    {
                        float v = src[k];
                        v = v > 1.f ? 1.f : (v < -1.f ? -1.f : v);
                        dst[k] = int16_t(v * 32767.f);
                    }
                }
                else
                    memcpy(dst, static_cast<const int16_t*>(buf) + done * ch, size_t(n * ch) * 2);
                WAVEHDR& h = s->hdr[free_];
                h.dwBufferLength = DWORD(n * ch * 2);
                h.dwFlags = 0;
                waveOutPrepareHeader(s->wo, &h, sizeof h);
                waveOutWrite(s->wo, &h, sizeof h);
                done += n;
                s->written += n;
            }
            return done;
        }

        void CallbackLoop(AaStream* s)
        {
            std::vector<uint8_t> buf(size_t(s->framesPerBuffer) * size_t(s->cfg.channels) * (s->cfg.format == 2 ? 4 : 2));
            while (s->cbRun)
            {
                Ctx c{};
                c.x[0] = reinterpret_cast<uint64_t>(s);
                c.x[1] = s->cfg.user;
                c.x[2] = reinterpret_cast<uint64_t>(buf.data());
                c.x[3] = uint64_t(s->framesPerBuffer);
                if (!RunGuestAt(s->cfg.callback - g_imageBase, c))
                    NativeFatal("AAudio: callback 0x%" PRIx64 " não traduzido", s->cfg.callback - g_imageBase);
                if (int32_t(c.x[0]) != 0)  // AAUDIO_CALLBACK_RESULT_STOP
                    break;
                AaQueue(s, buf.data(), s->framesPerBuffer, 1000000000);
            }
        }

        int32_t AaStart(AaStream* s)
        {
            if (s->state == ST_CLOSED)
                return AAUDIO_ERROR_INVALID_STATE;
            waveOutRestart(s->wo);
            s->state = ST_STARTED;
            if (s->cfg.callback && !s->cbRun)
            {
                s->cbRun = true;
                s->cbThread = std::thread(CallbackLoop, s);
            }
            return AAUDIO_OK;
        }

        int32_t AaStopLike(AaStream* s, int32_t st)
        {
            if (s->cbRun)
            {
                s->cbRun = false;
                if (s->cbThread.joinable())
                    s->cbThread.join();
            }
            if (st == ST_PAUSED)
                waveOutPause(s->wo);
            s->state = st;
            return AAUDIO_OK;
        }
        int32_t AaStop(AaStream* s) { return AaStopLike(s, ST_STOPPED); }
        int32_t AaPause(AaStream* s) { return AaStopLike(s, ST_PAUSED); }

        int32_t AaWrite(AaStream* s, const void* buf, int32_t frames, int64_t timeoutNs)
        {
            if (s->state != ST_STARTED && s->state != ST_OPEN)
                return AAUDIO_ERROR_INVALID_STATE;
            int64_t n = AaQueue(s, buf, frames, timeoutNs);
            return n == 0 && frames > 0 && timeoutNs > 0 ? AAUDIO_ERROR_TIMEOUT : int32_t(n);
        }

        int32_t AaClose(AaStream* s)
        {
            AaStopLike(s, ST_CLOSED);
            // let the queued audio finish so the consumed-frame count is complete
            for (int i = 0; i < 100; i++)
            {
                bool busy = false;
                for (auto& h : s->hdr)
                    busy |= !(h.dwFlags & WHDR_DONE);
                if (!busy)
                    break;
                WaitForSingleObject(s->ev, 20);
            }
            for (auto& h : s->hdr)
                if (h.dwFlags & WHDR_PREPARED)
                {
                    s->played += int64_t(h.dwBufferLength / (2 * s->cfg.channels));
                    waveOutUnprepareHeader(s->wo, &h, sizeof h);
                }
            waveOutReset(s->wo);
            waveOutClose(s->wo);
            CloseHandle(s->ev);
            NativeLog("android api: AAudio stream fechado: %" PRId64 " quadros escritos, %" PRId64 " consumidos pelo dispositivo",
                      s->written.load(), s->played.load());
            // the handle stays valid for the counters (getFramesRead after close)
            return AAUDIO_OK;
        }

        int32_t AaGetRate(AaStream* s) { return s->cfg.rate; }
        int32_t AaGetChannels(AaStream* s) { return s->cfg.channels; }
        int32_t AaGetFormat(AaStream* s) { return s->cfg.format; }
        int32_t AaGetState(AaStream* s) { return s->state; }
        int32_t AaGetBurst(AaStream* s) { return s->framesPerBuffer; }
        int32_t AaGetBufferSize(AaStream* s) { return s->framesPerBuffer * AaStream::kBuffers; }
        int64_t AaGetWritten(AaStream* s) { return s->written; }
        int64_t AaGetRead(AaStream* s)
        {
            for (auto& h : s->hdr)
                if ((h.dwFlags & WHDR_DONE) && (h.dwFlags & WHDR_PREPARED))
                {
                    s->played += int64_t(h.dwBufferLength / (2 * s->cfg.channels));
                    waveOutUnprepareHeader(s->wo, &h, sizeof h);
                    h.dwFlags = WHDR_DONE;
                }
            return s->played;
        }

        // ===========================================================================
        // liblog
        // ===========================================================================
        char Prio(int32_t p)
        {
            static const char k[] = "??VDIWEF";
            return p >= 0 && p < 8 ? k[p] : '?';
        }

        int32_t LogWrite(int32_t prio, const char* tag, const char* text)
        {
            NativeLog("[android %c/%s] %s", Prio(prio), tag ? tag : "", text ? text : "");
            return 1;
        }

        void LogPrintRaw(Ctx& c)
        {
            native::Enter(c);
            GuestArgs a = GuestArgs::FromRegisters(c, 3, 0);
            char buf[2048];
            size_t need = 0;
            FormatGuest(buf, sizeof buf, reinterpret_cast<const char*>(c.x[2]), a, &need);
            LogWrite(int32_t(c.x[0]), reinterpret_cast<const char*>(c.x[1]), buf);
            c.x[0] = 1;
        }

        void LogVprintRaw(Ctx& c)
        {
            native::Enter(c);
            GuestArgs a = GuestArgs::FromVaList(c.x[3]);
            char buf[2048];
            size_t need = 0;
            FormatGuest(buf, sizeof buf, reinterpret_cast<const char*>(c.x[2]), a, &need);
            LogWrite(int32_t(c.x[0]), reinterpret_cast<const char*>(c.x[1]), buf);
            c.x[0] = 1;
        }

        void LogAssertRaw(Ctx& c)
        {
            native::Enter(c);
            GuestArgs a = GuestArgs::FromRegisters(c, 3, 0);
            char buf[2048];
            size_t need = 0;
            FormatGuest(buf, sizeof buf, c.x[2] ? reinterpret_cast<const char*>(c.x[2]) : "", a, &need);
            NativeFatal("__android_log_assert(%s, %s): %s", c.x[0] ? reinterpret_cast<const char*>(c.x[0]) : "",
                        c.x[1] ? reinterpret_cast<const char*>(c.x[1]) : "", buf);
        }

        struct ApiEntry
        {
            const char* name;
            Function handler;
        };

#define GL(n) { "gl" #n, N<&Gl_##n> }
        const ApiEntry kApi[] = {
            // EGL
            { "eglGetDisplay", N<&EglGetDisplay> }, { "eglInitialize", N<&EglInitialize> },
            { "eglTerminate", N<&EglTerminate> }, { "eglBindAPI", N<&EglBindApi> },
            { "eglChooseConfig", N<&EglChooseConfig> }, { "eglGetConfigs", N<&EglGetConfigs> },
            { "eglGetConfigAttrib", N<&EglGetConfigAttrib> }, { "eglCreatePbufferSurface", N<&EglCreatePbufferSurface> },
            { "eglCreateWindowSurface", N<&EglCreateWindowSurface> }, { "eglCreateContext", N<&EglCreateContext> },
            { "eglMakeCurrent", N<&EglMakeCurrent> }, { "eglSwapBuffers", N<&EglSwapBuffers> },
            { "eglQuerySurface", N<&EglQuerySurface> }, { "eglDestroySurface", N<&EglDestroySurface> },
            { "eglDestroyContext", N<&EglDestroyContext> }, { "eglGetError", N<&EglGetError> },
            { "eglQueryString", N<&EglQueryString> }, { "eglGetCurrentContext", N<&EglGetCurrentContext> },
            { "eglGetCurrentSurface", N<&EglGetCurrentSurface> }, { "eglGetCurrentDisplay", N<&EglGetCurrentDisplay> },
            { "eglGetProcAddress", N<&EglGetProcAddress> }, { "eglSwapInterval", N<&EglSwapInterval> },
            // GLES 2/3
            GL(ActiveTexture), GL(AttachShader), GL(BindAttribLocation), GL(BindBuffer), GL(BindTexture),
            GL(BindRenderbuffer), GL(BindVertexArray), GL(BlendColor), GL(BlendEquation), GL(BlendEquationSeparate),
            GL(BlendFunc), GL(BlendFuncSeparate), GL(BufferData), GL(BufferSubData), GL(CheckFramebufferStatus),
            GL(Clear), GL(ClearColor), GL(ClearDepthf), GL(ClearStencil), GL(ColorMask), GL(CompileShader),
            GL(CreateProgram), GL(CreateShader), GL(CullFace), GL(DeleteBuffers), GL(DeleteFramebuffers),
            GL(DeleteProgram), GL(DeleteRenderbuffers), GL(DeleteShader), GL(DeleteTextures), GL(DeleteVertexArrays),
            GL(DepthFunc), GL(DepthMask), GL(DepthRangef), GL(DetachShader), GL(Disable), GL(DisableVertexAttribArray),
            GL(DrawArrays), GL(DrawBuffers), GL(DrawElements), GL(Enable), GL(EnableVertexAttribArray), GL(Finish),
            GL(Flush), GL(FramebufferRenderbuffer), GL(FramebufferTexture2D), GL(FrontFace), GL(GenBuffers),
            GL(GenFramebuffers), GL(GenRenderbuffers), GL(GenTextures), GL(GenVertexArrays), GL(GenerateMipmap),
            GL(GetAttribLocation), GL(GetBooleanv), GL(GetError), GL(GetFloatv), GL(GetProgramInfoLog), GL(GetProgramiv),
            GL(GetShaderInfoLog), GL(GetShaderiv), GL(GetString), GL(GetStringi), GL(GetUniformLocation), GL(IsEnabled),
            GL(LineWidth), GL(LinkProgram), GL(MapBufferRange), GL(PixelStorei), GL(PolygonOffset), GL(ReadPixels),
            GL(RenderbufferStorage), GL(Scissor), GL(ShaderSource), GL(StencilFunc), GL(StencilMask), GL(StencilOp),
            GL(TexParameterf), GL(TexParameteri), GL(Uniform1f), GL(Uniform1fv), GL(Uniform1i), GL(Uniform2f),
            GL(Uniform3f), GL(Uniform4f), GL(Uniform4fv), GL(UniformMatrix4fv), GL(UnmapBuffer), GL(UseProgram),
            GL(VertexAttrib4f), GL(VertexAttribPointer), GL(Viewport), GL(BindFramebuffer), GL(GetIntegerv),
            { "glTexImage2D", &Gl_TexImage2D_raw }, { "glTexSubImage2D", &Gl_TexSubImage2D_raw },
            // AAudio
            { "AAudio_createStreamBuilder", N<&AaCreateBuilder> },
            { "AAudioStreamBuilder_setSampleRate", N<&AaSetRate> },
            { "AAudioStreamBuilder_setChannelCount", N<&AaSetChannels> },
            { "AAudioStreamBuilder_setSamplesPerFrame", N<&AaSetChannels> },
            { "AAudioStreamBuilder_setFormat", N<&AaSetFormat> },
            { "AAudioStreamBuilder_setPerformanceMode", N<&AaSetPerf> },
            { "AAudioStreamBuilder_setSharingMode", N<&AaSetSharing> },
            { "AAudioStreamBuilder_setDirection", N<&AaSetDirection> },
            { "AAudioStreamBuilder_setBufferCapacityInFrames", N<&AaSetCapacity> },
            { "AAudioStreamBuilder_setDataCallback", N<&AaSetCallback> },
            { "AAudioStreamBuilder_setErrorCallback", N<&AaSetErrorCallback> },
            { "AAudioStreamBuilder_openStream", N<&AaOpen> }, { "AAudioStreamBuilder_delete", N<&AaDeleteBuilder> },
            { "AAudioStream_requestStart", N<&AaStart> }, { "AAudioStream_requestStop", N<&AaStop> },
            { "AAudioStream_requestPause", N<&AaPause> }, { "AAudioStream_write", N<&AaWrite> },
            { "AAudioStream_close", N<&AaClose> }, { "AAudioStream_getSampleRate", N<&AaGetRate> },
            { "AAudioStream_getChannelCount", N<&AaGetChannels> }, { "AAudioStream_getSamplesPerFrame", N<&AaGetChannels> },
            { "AAudioStream_getFormat", N<&AaGetFormat> }, { "AAudioStream_getState", N<&AaGetState> },
            { "AAudioStream_getFramesPerBurst", N<&AaGetBurst> }, { "AAudioStream_getBufferSizeInFrames", N<&AaGetBufferSize> },
            { "AAudioStream_getFramesWritten", N<&AaGetWritten> }, { "AAudioStream_getFramesRead", N<&AaGetRead> },
            // liblog
            { "__android_log_write", N<&LogWrite> }, { "__android_log_print", &LogPrintRaw },
            { "__android_log_vprint", &LogVprintRaw }, { "__android_log_assert", &LogAssertRaw },
        };
#undef GL
    }

    Function AndroidApiImport(const char* name)
    {
        for (const ApiEntry& e : kApi)
            if (!strcmp(e.name, name))
                return e.handler;
        return nullptr;
    }
}
