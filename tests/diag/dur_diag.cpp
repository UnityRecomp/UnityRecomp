// UnityRecomp diagnostic executable (dur.bat diag): tests the components built for
// Barbosa that do not depend on any game's metadata, against independent references.
//
//   dur_diag.exe VECTORS.bin PLAYER_DIR [--json OUT.json] [--tradutor DLL_DIR]
//
//   etc_decoder     the ETC1/ETC2/EAC decoder of recomp/winbuild/texture_decode_compat.cpp
//                   against texture2ddecoder (tools/diag_vectors.py), every format, every
//                   texel of random blocks (all ETC2 modes)
//   etc_detour      the same component's detour on the official UnityPlayer.dll of
//                   PLAYER_DIR: the function is found by its code, patched, ETC goes to the
//                   decoder and DXT1 still reaches the player's own code (trampoline)
//   gles            an OpenGL ES 3.0 context through WGL_EXT_create_context_es2_profile (the
//                   player's -force-gles path): version, renderer, ETC2/ASTC extensions, one
//                   ES 3.00 program compiled, linked and drawn into a framebuffer
//   tradutor        the translated test DLL (dur.bat test-tradutor): guest C++ exceptions,
//                   NEON and FP rounding cases run in this process
//   cpu             host CPU features the translated code may use (informative)
//
// Every test prints one line and goes to OUT.json; exit code = number of FAIL.
#include "../../recomp/winbuild/texture_decode_compat.cpp"  // decoder + detour (same translation unit)

#include <GL/gl.h>
#include <intrin.h>
#include <cstdio>
#include <string>
#include <vector>
#include <map>

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

extern "C" uint64_t ref_exceptions(uint64_t, uint64_t, uint64_t);
extern "C" uint64_t ref_vector_loops(uint64_t, uint64_t, uint64_t);

namespace
{
    struct Result { std::string name, status, detail; };
    std::vector<Result> g_results;

    void Report(const char* name, const char* status, const char* fmt, ...)
    {
        char buf[2048];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        g_results.push_back({ name, status, buf });
        printf("%-5s %-12s %s\n", status, name, buf);
        fflush(stdout);
    }

    struct Image { int fmt, w, h; std::vector<uint8_t> data, rgba; };
    std::map<int, std::vector<uint8_t>> g_gpu;   // format -> RGBA the GPU decoded (TestGpuReference)

    std::vector<Image> LoadVectors(const char* path)
    {
        std::vector<Image> v;
        FILE* f = fopen(path, "rb");
        if (!f) return v;
        char magic[4];
        uint32_t n = 0;
        if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "DURV", 4) || fread(&n, 4, 1, f) != 1) { fclose(f); return v; }
        for (uint32_t i = 0; i < n; ++i)
        {
            Image im;
            int32_t hdr[3];
            uint32_t size;
            if (fread(hdr, 4, 3, f) != 3 || fread(&size, 4, 1, f) != 1) break;
            im.fmt = hdr[0]; im.w = hdr[1]; im.h = hdr[2];
            im.data.resize(size);
            im.rgba.resize(size_t(im.w) * im.h * 4);
            if (fread(im.data.data(), 1, size, f) != size || fread(im.rgba.data(), 1, im.rgba.size(), f) != im.rgba.size()) break;
            v.push_back(std::move(im));
        }
        fclose(f);
        return v;
    }

    // texels that differ, and the largest channel difference
    void Compare(const uint8_t* a, const uint8_t* b, size_t texels, size_t* bad, int* maxd)
    {
        *bad = 0;
        *maxd = 0;
        for (size_t t = 0; t < texels; ++t)
        {
            int d = 0;
            for (int ch = 0; ch < 4; ++ch)
                d = std::max(d, abs(int(a[t * 4 + ch]) - int(b[t * 4 + ch])));
            if (d) { ++*bad; *maxd = std::max(*maxd, d); }
        }
    }

    const char* FormatName(int f)
    {
        switch (f)
        {
        case 34: return "ETC_RGB4"; case 45: return "ETC2_RGB"; case 46: return "ETC2_RGBA1"; case 47: return "ETC2_RGBA8";
        case 41: return "EAC_R"; case 42: return "EAC_R_SIGNED"; case 43: return "EAC_RG"; case 44: return "EAC_RG_SIGNED";
        case 10: return "DXT1";
        }
        return "?";
    }

    void TestDecoder(const std::vector<Image>& vec)
    {
        if (vec.empty()) { Report("etc_decoder", "FAIL", "vetores de referência ausentes (tools/diag_vectors.py)"); return; }
        std::string detail;
        int worst = 0, formats = 0;
        size_t texels = 0, badTotal = 0, signedDiff = 0;
        for (auto& im : vec)
        {
            if (!IsHandled(im.fmt)) continue;
            std::vector<uint8_t> out(im.rgba.size());
            DecodeImage(im.fmt, im.w, im.h, im.data.data(), im.w, im.h, out.data());
            size_t bad;
            int maxd;
            Compare(out.data(), im.rgba.data(), size_t(im.w) * im.h, &bad, &maxd);
            size_t conv = 0;
            if (im.fmt == 46)
            {
                // punch-through transparent texels: the project writes (0,0,0,0) like the GPU
                // (etc_gpu); texture2ddecoder keeps the RGB with alpha 0
                for (size_t t = 0; t < size_t(im.w) * im.h; ++t)
                    if (out[t * 4 + 3] == 0 && im.rgba[t * 4 + 3] == 0 && memcmp(&out[t * 4], &im.rgba[t * 4], 4)) ++conv;
            }
            if ((im.fmt == 42 || im.fmt == 44) && maxd <= 2) conv = bad;   // signed 11-bit -> 8-bit convention
            char b[160];
            snprintf(b, sizeof b, "%s%s %zu/%d dif (max %d)%s", detail.empty() ? "" : "; ", FormatName(im.fmt), bad, im.w * im.h, maxd,
                     conv ? (im.fmt == 46 ? " [todas em texels transparentes: RGB]" : " [conversão assinada 11->8 bits]") : "");
            detail += b;
            if (bad > conv) worst = std::max(worst, maxd);
            if (im.fmt == 42 || im.fmt == 44) signedDiff += conv;
            badTotal += bad - conv;
            texels += size_t(im.w) * im.h;
            ++formats;
        }
        // the only differences left must be conventions (classified above); signed EAC has no
        // GPU reference in an RGBA8 target, so its convention difference stays a WARN
        const char* st = badTotal ? "FAIL" : signedDiff ? "WARN" : "PASS";
        Report("etc_decoder", st, "%d formatos, %zu texels contra texture2ddecoder: %s", formats, texels, detail.c_str());
    }

    int SehCall(DecompressFn fn, int src, int w, int h, const uint8_t* data, uint8_t* out, bool* ret)
    {
        __try { *ret = fn(src, 4, w, h, reinterpret_cast<const uint32_t*>(data), w, h, reinterpret_cast<uint32_t*>(out)); return 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return int(GetExceptionCode()); }
    }

    void TestDetour(const std::vector<Image>& vec, const wchar_t* playerDir)
    {
        std::wstring dll = std::wstring(playerDir) + L"\\UnityPlayer.dll";
        SetDllDirectoryW(playerDir);
        HMODULE player = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!player) { Report("etc_detour", "FAIL", "LoadLibrary UnityPlayer.dll falhou (erro %lu)", GetLastError()); return; }
        uint8_t* target = FindInText(player);
        if (!target) { Report("etc_detour", "FAIL", "DecompressNativeTextureFormat não encontrada pelo código nesta versão do player"); return; }
        size_t rva = size_t(target - reinterpret_cast<uint8_t*>(player));
        Install();
        if (!g_original) { Report("etc_detour", "FAIL", "encontrada em UnityPlayer+0x%zx, mas o desvio não foi instalado", rva); return; }
        auto fn = reinterpret_cast<DecompressFn>(target);
        std::string detail;
        bool pass = true;
        for (auto& im : vec)
        {
            if (im.fmt != 47 && im.fmt != 10) continue;
            std::vector<uint8_t> out(im.rgba.size(), 0);
            bool ret = false;
            int e = SehCall(fn, im.fmt, im.w, im.h, im.data.data(), out.data(), &ret);
            char b[200];
            if (e) { snprintf(b, sizeof b, "; %s: exceção 0x%08X", FormatName(im.fmt), unsigned(e)); detail += b; pass = false; continue; }
            size_t bad;
            int maxd;
            // ETC2_RGBA8: the project's decoder, exact. DXT1: the player's own code reached through
            // the trampoline, against the GPU (BC1 interpolation may round differently: a few
            // steps of tolerance in RGB; alpha, the 1-bit transparency, must match)
            const std::vector<uint8_t>* ref = &im.rgba;
            const char* refName = "texture2ddecoder";
            if (g_gpu.count(im.fmt)) { ref = &g_gpu[im.fmt]; refName = "GPU"; }
            Compare(out.data(), ref->data(), size_t(im.w) * im.h, &bad, &maxd);
            size_t alpha = 0, farTexels = 0;
            for (size_t t = 0; t < size_t(im.w) * im.h; ++t)
            {
                alpha += out[t * 4 + 3] != (*ref)[t * 4 + 3];
                for (int ch = 0; ch < 3; ++ch)
                    if (abs(int(out[t * 4 + ch]) - int((*ref)[t * 4 + ch])) > 8) { ++farTexels; break; }
            }
            snprintf(b, sizeof b, "; %s %s: retorno %d, contra %s %zu/%d texels diferentes (max %d; alfa diferente %zu)", FormatName(im.fmt),
                     im.fmt == 10 ? "(código do player pelo trampolim)" : "(decodificador do projeto)", int(ret), refName, bad,
                     im.w * im.h, maxd, alpha);
            detail += b;
            if (!ret || (im.fmt == 47 && bad) || (im.fmt == 10 && (alpha || farTexels))) pass = false;
        }
        Report("etc_detour", pass ? "PASS" : "FAIL", "DecompressNativeTextureFormat em UnityPlayer+0x%zx, desviada%s", rva, detail.c_str());
    }

    // ---------------------------------------------------------------- GLES
    typedef HGLRC(WINAPI* PFN_CreateCtx)(HDC, HGLRC, const int*);
    typedef GLuint(APIENTRY* PFN_CreateShader)(GLenum);
    typedef void(APIENTRY* PFN_ShaderSource)(GLuint, GLsizei, const char* const*, const GLint*);
    typedef void(APIENTRY* PFN_CompileShader)(GLuint);
    typedef void(APIENTRY* PFN_GetShaderiv)(GLuint, GLenum, GLint*);
    typedef void(APIENTRY* PFN_GetShaderInfoLog)(GLuint, GLsizei, GLsizei*, char*);
    typedef GLuint(APIENTRY* PFN_CreateProgram)();
    typedef void(APIENTRY* PFN_AttachShader)(GLuint, GLuint);
    typedef void(APIENTRY* PFN_LinkProgram)(GLuint);
    typedef void(APIENTRY* PFN_GetProgramiv)(GLuint, GLenum, GLint*);
    typedef void(APIENTRY* PFN_UseProgram)(GLuint);
    typedef void(APIENTRY* PFN_GenFramebuffers)(GLsizei, GLuint*);
    typedef void(APIENTRY* PFN_BindFramebuffer)(GLenum, GLuint);
    typedef void(APIENTRY* PFN_FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    typedef void(APIENTRY* PFN_GenVertexArrays)(GLsizei, GLuint*);
    typedef void(APIENTRY* PFN_BindVertexArray)(GLuint);

    typedef void(APIENTRY* PFN_CompressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void*);

    // The GPU as reference: every compressed format the ES context accepts is
    // uploaded as is and read back texel by texel (texelFetch into an RGBA8
    // framebuffer), then compared with the project's decoder. Signed EAC is left
    // out: the GPU samples [-1, 1], which an RGBA8 target cannot hold.
    void TestGpuReference(const std::vector<Image>& vec, PFN_CreateShader glCreateShader, PFN_ShaderSource glShaderSource,
                          PFN_CompileShader glCompileShader, PFN_CreateProgram glCreateProgram, PFN_AttachShader glAttachShader,
                          PFN_LinkProgram glLinkProgram, PFN_UseProgram glUseProgram, PFN_GenFramebuffers glGenFramebuffers,
                          PFN_BindFramebuffer glBindFramebuffer, PFN_FramebufferTexture2D glFramebufferTexture2D,
                          const std::string& extensions)
    {
        auto glCompressedTexImage2D = (PFN_CompressedTexImage2D)wglGetProcAddress("glCompressedTexImage2D");
        if (!glCompressedTexImage2D || vec.empty()) { Report("etc_gpu", "FAIL", "glCompressedTexImage2D ou vetores ausentes"); return; }
        const char* vs = "#version 300 es\nvoid main(){ vec2 p = vec2(float((gl_VertexID<<1)&2), float(gl_VertexID&2)); gl_Position = vec4(p*2.0-1.0,0.0,1.0); }";
        const char* fs = "#version 300 es\nprecision highp float; uniform highp sampler2D t; out vec4 c; void main(){ c = texelFetch(t, ivec2(gl_FragCoord.xy), 0); }";
        GLuint s[2] = { glCreateShader(0x8B31), glCreateShader(0x8B30) };
        glShaderSource(s[0], 1, &vs, nullptr);
        glShaderSource(s[1], 1, &fs, nullptr);
        glCompileShader(s[0]);
        glCompileShader(s[1]);
        GLuint prog = glCreateProgram();
        glAttachShader(prog, s[0]);
        glAttachShader(prog, s[1]);
        glLinkProgram(prog);
        bool etc1 = extensions.find("GL_OES_compressed_ETC1_RGB8_texture") != std::string::npos;
        bool s3tc = extensions.find("GL_EXT_texture_compression_dxt1") != std::string::npos ||
                    extensions.find("GL_EXT_texture_compression_s3tc") != std::string::npos;
        std::string detail;
        bool fail = false;
        for (auto& im : vec)
        {
            GLenum gl = 0;
            switch (im.fmt)
            {
            case 34: gl = etc1 ? 0x8D64 : 0; break;
            case 45: gl = 0x9274; break;
            case 46: gl = 0x9276; break;
            case 47: gl = 0x9278; break;
            case 41: gl = 0x9270; break;
            case 43: gl = 0x9272; break;
            case 10: gl = s3tc ? 0x83F1 : 0; break;
            }
            if (!gl) continue;
            while (glGetError()) {}
            GLuint src, dst, fbo;
            glGenTextures(1, &src);
            glBindTexture(GL_TEXTURE_2D, src);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glCompressedTexImage2D(GL_TEXTURE_2D, 0, gl, im.w, im.h, 0, GLsizei(im.data.size()), im.data.data());
            GLenum upErr = glGetError();
            glGenTextures(1, &dst);
            glBindTexture(GL_TEXTURE_2D, dst);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, im.w, im.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(0x8D40, fbo);
            glFramebufferTexture2D(0x8D40, 0x8CE0, GL_TEXTURE_2D, dst, 0);
            glViewport(0, 0, im.w, im.h);
            glBindTexture(GL_TEXTURE_2D, src);
            glUseProgram(prog);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            std::vector<uint8_t> gpu(size_t(im.w) * im.h * 4), ours(gpu.size());
            glReadPixels(0, 0, im.w, im.h, GL_RGBA, GL_UNSIGNED_BYTE, gpu.data());
            GLenum err = glGetError();
            char b[200];
            if (upErr || err)
            {
                snprintf(b, sizeof b, "%s%s: erro GL 0x%x/0x%x", detail.empty() ? "" : "; ", FormatName(im.fmt), upErr, err);
                detail += b;
                continue;
            }
            size_t bad, badRef;
            int maxd, maxdRef;
            Compare(gpu.data(), im.rgba.data(), size_t(im.w) * im.h, &badRef, &maxdRef);
            if (im.fmt == 10)
            {
                g_gpu[10] = gpu;
                snprintf(b, sizeof b, "%sDXT1 (GPU x texture2ddecoder) %zu dif (max %d)", detail.empty() ? "" : "; ", badRef, maxdRef);
                detail += b;
                continue;  // the project has no DXT1 decoder: the player's is compared in etc_detour
            }
            g_gpu[im.fmt] = gpu;
            DecodeImage(im.fmt, im.w, im.h, im.data.data(), im.w, im.h, ours.data());
            Compare(ours.data(), gpu.data(), size_t(im.w) * im.h, &bad, &maxd);
            // EAC 11-bit -> 8-bit: the GPU rounds value/2047*255, a decoder may truncate (1 step)
            bool ok = bad == 0 || ((im.fmt == 41 || im.fmt == 43) && maxd <= 1);
            fail |= !ok;
            snprintf(b, sizeof b, "%s%s %zu/%d dif da GPU (max %d)%s", detail.empty() ? "" : "; ", FormatName(im.fmt), bad, im.w * im.h, maxd,
                     badRef ? " [texture2ddecoder difere da GPU]" : "");
            detail += b;
        }
        Report("etc_gpu", fail ? "FAIL" : "PASS", "decodificador do projeto contra a decodificação da GPU: %s", detail.c_str());
    }

    void TestGles(const std::vector<Image>& vec)
    {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSW wc = {};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = inst;
        wc.lpszClassName = L"DurDiagGL";
        RegisterClassW(&wc);
        HWND wnd = CreateWindowW(L"DurDiagGL", L"dur_diag", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, inst, nullptr);
        HDC dc = GetDC(wnd);
        PIXELFORMATDESCRIPTOR pfd = { sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
        SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
        HGLRC legacy = wglCreateContext(dc);
        wglMakeCurrent(dc, legacy);
        auto create = (PFN_CreateCtx)wglGetProcAddress("wglCreateContextAttribsARB");
        auto exts = (const char* (WINAPI*)(HDC))wglGetProcAddress("wglGetExtensionsStringARB");
        bool es = exts && strstr(exts(dc), "WGL_EXT_create_context_es2_profile");
        if (!create || !es)
        {
            Report("gles", "FAIL", "driver sem WGL_EXT_create_context_es2_profile: o player não abre contexto GLES (-force-gles)");
            return;
        }
        const int attrs[] = { 0x2091, 3, 0x2092, 0, 0x9126, 0x0004, 0 };  // major 3, minor 0, ES2 profile bit
        HGLRC ctx = create(dc, nullptr, attrs);
        if (!ctx) { Report("gles", "FAIL", "wglCreateContextAttribsARB(ES 3.0) falhou (%lu)", GetLastError()); return; }
        wglMakeCurrent(dc, ctx);
        wglDeleteContext(legacy);
        std::string ver = (const char*)glGetString(GL_VERSION), ren = (const char*)glGetString(GL_RENDERER);
        std::string ext = (const char*)glGetString(GL_EXTENSIONS) ? (const char*)glGetString(GL_EXTENSIONS) : "";
        bool astc = ext.find("GL_KHR_texture_compression_astc_ldr") != std::string::npos;
        // ETC2/EAC are core in ES 3.0: the compressed formats the driver reports
        GLint nfmt = 0;
        glGetIntegerv(0x86A2 /*GL_NUM_COMPRESSED_TEXTURE_FORMATS*/, &nfmt);
        std::vector<GLint> fmts(nfmt > 0 ? nfmt : 0);
        if (nfmt > 0) glGetIntegerv(0x86A3, fmts.data());
        bool etc2 = std::find(fmts.begin(), fmts.end(), 0x9278 /*GL_COMPRESSED_RGBA8_ETC2_EAC*/) != fmts.end();

#define GLP(T, n) auto n = (T)wglGetProcAddress(#n)
        GLP(PFN_CreateShader, glCreateShader); GLP(PFN_ShaderSource, glShaderSource); GLP(PFN_CompileShader, glCompileShader);
        GLP(PFN_GetShaderiv, glGetShaderiv); GLP(PFN_GetShaderInfoLog, glGetShaderInfoLog); GLP(PFN_CreateProgram, glCreateProgram);
        GLP(PFN_AttachShader, glAttachShader); GLP(PFN_LinkProgram, glLinkProgram); GLP(PFN_GetProgramiv, glGetProgramiv);
        GLP(PFN_UseProgram, glUseProgram); GLP(PFN_GenFramebuffers, glGenFramebuffers); GLP(PFN_BindFramebuffer, glBindFramebuffer);
        GLP(PFN_FramebufferTexture2D, glFramebufferTexture2D); GLP(PFN_GenVertexArrays, glGenVertexArrays); GLP(PFN_BindVertexArray, glBindVertexArray);
        const char* vs = "#version 300 es\nvoid main(){ vec2 p = vec2(float((gl_VertexID<<1)&2), float(gl_VertexID&2)); gl_Position = vec4(p*2.0-1.0,0.0,1.0); }";
        const char* fs = "#version 300 es\nprecision mediump float; out vec4 c; void main(){ c = vec4(0.25,0.5,0.75,1.0); }";
        GLuint s[2] = { glCreateShader(0x8B31), glCreateShader(0x8B30) };
        const char* src[2] = { vs, fs };
        std::string log;
        GLint ok = 1;
        for (int i = 0; i < 2; ++i)
        {
            glShaderSource(s[i], 1, &src[i], nullptr);
            glCompileShader(s[i]);
            GLint c = 0;
            glGetShaderiv(s[i], 0x8B81, &c);
            if (!c) { char b[512] = ""; glGetShaderInfoLog(s[i], 511, nullptr, b); log += b; ok = 0; }
        }
        GLuint prog = glCreateProgram();
        glAttachShader(prog, s[0]);
        glAttachShader(prog, s[1]);
        glLinkProgram(prog);
        GLint linked = 0;
        glGetProgramiv(prog, 0x8B82, &linked);
        GLuint tex, fbo, vao;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(0x8D40, fbo);
        glFramebufferTexture2D(0x8D40, 0x8CE0, GL_TEXTURE_2D, tex, 0);
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glViewport(0, 0, 16, 16);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glUseProgram(prog);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        uint8_t px[4] = {};
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        GLenum err = glGetError();
        bool drawn = abs(px[0] - 64) <= 1 && abs(px[1] - 128) <= 1 && abs(px[2] - 191) <= 1 && px[3] == 255;
        Report("gles", ok && linked && drawn && !err ? "PASS" : "FAIL",
               "%s | %s | ETC2 listado: %s, ASTC: %s | programa ES 3.00 %s, desenho %s (pixel %d,%d,%d,%d), glGetError 0x%x%s%s",
               ver.c_str(), ren.c_str(), etc2 ? "sim" : "não", astc ? "sim" : "não", ok && linked ? "compilado e linkado" : "FALHOU",
               drawn ? "correto" : "INCORRETO", px[0], px[1], px[2], px[3], err, log.empty() ? "" : " | ", log.c_str());
        TestGpuReference(vec, glCreateShader, glShaderSource, glCompileShader, glCreateProgram, glAttachShader, glLinkProgram,
                         glUseProgram, glGenFramebuffers, glBindFramebuffer, glFramebufferTexture2D, ext);
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(ctx);
        ReleaseDC(wnd, dc);
        DestroyWindow(wnd);
    }

    // ------------------------------------------------- translated test DLL
    int SehU(uint64_t(*f)(uint64_t, uint64_t, uint64_t), uint64_t a, uint64_t b, uint64_t c, uint64_t* r)
    {
        __try { *r = f(a, b, c); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return int(GetExceptionCode()); }
    }

    void TestTranslated(const char* dir)
    {
        std::string p = std::string(dir) + "\\durtradutor.dll";
        HMODULE h = LoadLibraryA(p.c_str());
        if (!h) { Report("tradutor", "FAIL", "durtradutor.dll não carregou (%lu): rode dur.bat test-tradutor", GetLastError()); return; }
        typedef uint64_t (*U)(uint64_t, uint64_t, uint64_t);
        typedef double (*D)(double, double);
        auto exc = (U)GetProcAddress(h, "dt_exceptions");
        auto vec = (U)GetProcAddress(h, "dt_vector_loops");
        auto rnd = (D)GetProcAddress(h, "dt_fp_round");
        if (!exc || !vec || !rnd) { Report("tradutor", "FAIL", "exportações dt_* ausentes"); return; }
        // the same source compiled natively for x64 (tests/translator/casos.cpp, ref_*) is the reference
        uint64_t r1 = 0, r2 = 0;
        int e1 = SehU(exc, 3, 5, 7, &r1), e2 = SehU(vec, 0x0123456789ABCDEFull, 0xDEADBEEFCAFEBABEull, 0x1234, &r2);
        uint64_t x1 = ref_exceptions(3, 5, 7), x2 = ref_vector_loops(0x0123456789ABCDEFull, 0xDEADBEEFCAFEBABEull, 0x1234);
        double r3 = rnd(1.5, 0.0), r4 = rnd(2.5, 0.0), r5 = rnd(-1.5, 0.0);
        bool ok = !e1 && !e2 && r1 == x1 && r2 == x2 && r3 == 37.0 && r4 == 64.0 && r5 == -39.0;
        Report("tradutor", ok ? "PASS" : "FAIL",
               "exceções C++ do convidado: %s (0x%llx, nativo 0x%llx); NEON widening: %s (0x%llx, nativo 0x%llx); "
               "fp_round(1.5/2.5/-1.5) = %g/%g/%g (esperado 37/64/-39)",
               e1 ? "EXCEÇÃO" : "ok", (unsigned long long)r1, (unsigned long long)x1, e2 ? "EXCEÇÃO" : "ok",
               (unsigned long long)r2, (unsigned long long)x2, r3, r4, r5);
    }

    void TestCpu()
    {
        int r[4];
        __cpuid(r, 0);
        char vendor[13] = {};
        memcpy(vendor, &r[1], 4); memcpy(vendor + 4, &r[3], 4); memcpy(vendor + 8, &r[2], 4);
        __cpuid(r, 1);
        bool sse41 = r[2] & (1 << 19), sse42 = r[2] & (1 << 20), popcnt = r[2] & (1 << 23), fma = r[2] & (1 << 12), aes = r[2] & (1 << 25);
        bool cx16 = r[2] & (1 << 13);
        __cpuidex(r, 7, 0);
        bool avx2 = r[1] & (1 << 5), bmi2 = r[1] & (1 << 8);
        char brand[49] = {};
        for (int i = 0; i < 3; ++i) { __cpuid(r, 0x80000002 + i); memcpy(brand + i * 16, r, 16); }
        Report("cpu", cx16 ? "PASS" : "FAIL", "%s (%s): cmpxchg16b %s (obrigatório: atômicos de 128 bits), SSE4.1 %d, SSE4.2 %d, POPCNT %d, FMA %d, AVX2 %d, BMI2 %d, AES %d",
               brand, vendor, cx16 ? "sim" : "NÃO", sse41, sse42, popcnt, fma, avx2, bmi2, aes);
    }
}

int main(int argc, char** argv)
{
    if (argc < 3) { printf("uso: dur_diag VETORES.bin PASTA_DO_PLAYER [--json OUT.json] [--tradutor PASTA_DLL]\n"); return 100; }
    const char* json = nullptr;
    const char* trad = nullptr;
    for (int i = 3; i + 1 < argc; ++i)
    {
        if (!strcmp(argv[i], "--json")) json = argv[i + 1];
        if (!strcmp(argv[i], "--tradutor")) trad = argv[i + 1];
    }
    wchar_t playerDir[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, playerDir, MAX_PATH);
    auto vec = LoadVectors(argv[1]);
    TestCpu();
    TestDecoder(vec);
    TestGles(vec);                // also decodes every format on the GPU (reference of etc_gpu and etc_detour)
    TestDetour(vec, playerDir);
    if (trad) TestTranslated(trad);
    int fails = 0;
    for (auto& r : g_results) fails += r.status == "FAIL";
    if (json)
    {
        FILE* f = fopen(json, "w");
        if (f)
        {
            fprintf(f, "{\"testes\": [\n");
            for (size_t i = 0; i < g_results.size(); ++i)
            {
                std::string d;
                for (char c : g_results[i].detail) { if (c == '"' || c == '\\') d += '\\'; if ((unsigned char)c >= 0x20) d += c; }
                fprintf(f, " {\"nome\": \"%s\", \"status\": \"%s\", \"detalhe\": \"%s\"}%s\n", g_results[i].name.c_str(),
                        g_results[i].status.c_str(), d.c_str(), i + 1 < g_results.size() ? "," : "");
            }
            fprintf(f, "]}\n");
            fclose(f);
        }
    }
    printf("\n%d testes, %d FAIL\n", int(g_results.size()), fails);
    return fails;
}
