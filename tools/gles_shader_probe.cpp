// GLES program probe on the Windows GPU, independent of any game.
//
//   gles_shader_probe.exe PROGRAMS_DIR OUT.jsonl [--es 2|3] [--limit N]
//
// Opens an OpenGL ES context through WGL_EXT_create_context_es2_profile (what the
// Unity Windows player does with -force-gles), then for every PROGRAMS_DIR/*.glsl
// (a Unity GLES program text: "#ifdef VERTEX ... #endif #ifdef FRAGMENT ... #endif")
// builds the vertex and fragment shaders the way the player does (#version first,
// then #define VERTEX / FRAGMENT), links them, draws one triangle covering the
// viewport into a 64x64 RGBA8 framebuffer with identity matrices, constant vertex
// inputs and a 4x4 test texture on every sampler, and records compile/link logs,
// the GL error state and how many pixels the draw changed. Nothing is skipped
// silently: every program gets one JSON line.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <algorithm>

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_ACTIVE_UNIFORMS 0x8B86
#define GL_ACTIVE_ATTRIBUTES 0x8B89
#define GL_FLOAT_VEC2 0x8B50
#define GL_FLOAT_VEC3 0x8B51
#define GL_FLOAT_VEC4 0x8B52
#define GL_INT_VEC4 0x8B55
#define GL_FLOAT_MAT2 0x8B5A
#define GL_FLOAT_MAT3 0x8B5B
#define GL_FLOAT_MAT4 0x8B5C
#define GL_SAMPLER_2D 0x8B5E
#define GL_SAMPLER_3D 0x8B5F
#define GL_SAMPLER_CUBE 0x8B60
#define GL_SAMPLER_2D_SHADOW 0x8B62
#define GL_SAMPLER_2D_ARRAY 0x8DC1
#define GL_ARRAY_BUFFER 0x8892
#define GL_STATIC_DRAW 0x88E4
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_DEPTH_COMPONENT16 0x81A5
#define GL_RGBA8 0x8058
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_TEXTURE0 0x84C0
#define GL_TEXTURE_3D 0x806F
#define GL_TEXTURE_CUBE_MAP 0x8513
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X 0x8515
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB 0x9126
#define WGL_CONTEXT_ES2_PROFILE_BIT_EXT 0x0004
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x0001

#define GLFUNCS(X) \
    X(GLuint, glCreateShader, (GLenum)) X(void, glShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*)) \
    X(void, glCompileShader, (GLuint)) X(void, glGetShaderiv, (GLuint, GLenum, GLint*)) \
    X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) X(GLuint, glCreateProgram, (void)) \
    X(void, glAttachShader, (GLuint, GLuint)) X(void, glLinkProgram, (GLuint)) \
    X(void, glGetProgramiv, (GLuint, GLenum, GLint*)) X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) \
    X(void, glUseProgram, (GLuint)) X(void, glDeleteShader, (GLuint)) X(void, glDeleteProgram, (GLuint)) \
    X(void, glGetActiveAttrib, (GLuint, GLuint, GLsizei, GLsizei*, GLint*, GLenum*, GLchar*)) \
    X(GLint, glGetAttribLocation, (GLuint, const GLchar*)) \
    X(void, glGetActiveUniform, (GLuint, GLuint, GLsizei, GLsizei*, GLint*, GLenum*, GLchar*)) \
    X(GLint, glGetUniformLocation, (GLuint, const GLchar*)) X(void, glUniform1i, (GLint, GLint)) \
    X(void, glUniform4fv, (GLint, GLsizei, const GLfloat*)) X(void, glUniform3fv, (GLint, GLsizei, const GLfloat*)) \
    X(void, glUniform2fv, (GLint, GLsizei, const GLfloat*)) X(void, glUniform1fv, (GLint, GLsizei, const GLfloat*)) \
    X(void, glUniform4iv, (GLint, GLsizei, const GLint*)) \
    X(void, glUniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    X(void, glUniformMatrix3fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    X(void, glGenBuffers, (GLsizei, GLuint*)) X(void, glBindBuffer, (GLenum, GLuint)) \
    X(void, glBufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
    X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)) \
    X(void, glEnableVertexAttribArray, (GLuint)) X(void, glDisableVertexAttribArray, (GLuint)) \
    X(void, glVertexAttrib4f, (GLuint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, glGenFramebuffers, (GLsizei, GLuint*)) X(void, glBindFramebuffer, (GLenum, GLuint)) \
    X(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(void, glGenRenderbuffers, (GLsizei, GLuint*)) X(void, glBindRenderbuffer, (GLenum, GLuint)) \
    X(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei)) \
    X(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) X(GLenum, glCheckFramebufferStatus, (GLenum)) \
    X(void, glActiveTexture, (GLenum))

#define DECL(r, n, a) typedef r(APIENTRY* PFN_##n) a; static PFN_##n p_##n;
GLFUNCS(DECL)
#undef DECL
typedef HGLRC(WINAPI* PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int*);
using TexImage3D = void (APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei,
    GLint, GLenum, GLenum, const void*);
using GenVertexArrays = void (APIENTRY*)(GLsizei, GLuint*);
using BindVertexArray = void (APIENTRY*)(GLuint);

static std::string Json(const std::string& s)
{
    std::string o = "\"";
    for (unsigned char ch : s)
    {
        if (ch == '"' || ch == '\\') { o += '\\'; o += (char)ch; }
        else if (ch == '\n') o += "\\n";
        else if (ch < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", ch); o += b; }
        else if (ch < 0x80) o += (char)ch;
        else o += '?';
    }
    return o + "\"";
}

// Unity's GLES text holds both stages; the player moves #version to the top and
// defines the stage. Lines "#version ..." are taken out of the body.
static std::string Stage(const std::string& text, const char* stage, std::string& version)
{
    std::istringstream in(text);
    std::string line, body;
    version.clear();
    while (std::getline(in, line))
    {
        if (line.rfind("#version", 0) == 0)
        {
            if (version.empty())
                version = line;
            continue;
        }
        body += line + "\n";
    }
    if (version.empty())
        version = "#version 100";
    return version + "\n#define " + stage + " 1\n" + body;
}

static GLuint Compile(GLenum type, const std::string& src, bool& ok, std::string& log)
{
    GLuint s = p_glCreateShader(type);
    const char* p = src.c_str();
    p_glShaderSource(s, 1, &p, nullptr);
    p_glCompileShader(s);
    GLint st = 0, len = 0;
    p_glGetShaderiv(s, GL_COMPILE_STATUS, &st);
    p_glGetShaderiv(s, GL_INFO_LOG_LENGTH, &len);
    log.assign(len > 1 ? len : 0, '\0');
    if (len > 1)
        p_glGetShaderInfoLog(s, len, nullptr, log.data());
    while (!log.empty() && log.back() == '\0') log.pop_back();
    ok = st != 0;
    return s;
}

static bool Contains(const char* name, const char* part) { return strstr(name, part) != nullptr; }

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: gles_shader_probe PROGRAMS_DIR OUT.jsonl [--es 2|3 | --core 1] [--limit N] [--lut 1|2]\n");
        return 2;
    }
    int esMajor = 2, limit = 0, lut = 1;
    bool core = false;
    for (int i = 3; i + 1 < argc; i += 2)
    {
        if (!strcmp(argv[i], "--es")) esMajor = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--core")) core = atoi(argv[i + 1]) == 1;
        else if (!strcmp(argv[i], "--limit")) limit = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--lut")) lut = atoi(argv[i + 1]);
    }
    WNDCLASSA wc{};
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "GlesProbe";
    RegisterClassA(&wc);
    HWND wnd = CreateWindowA("GlesProbe", "probe", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    HDC dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pfd{sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    pfd.cDepthBits = 24;
    SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
    HGLRC legacy = wglCreateContext(dc);
    wglMakeCurrent(dc, legacy);
    auto create = (PFN_wglCreateContextAttribsARB)wglGetProcAddress("wglCreateContextAttribsARB");
    if (!create)
    {
        fprintf(stderr, "FAIL: wglCreateContextAttribsARB not available\n");
        return 1;
    }
    int attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, core ? 3 : esMajor, WGL_CONTEXT_MINOR_VERSION_ARB, core ? 3 : 0,
                   WGL_CONTEXT_PROFILE_MASK_ARB, core ? WGL_CONTEXT_CORE_PROFILE_BIT_ARB : WGL_CONTEXT_ES2_PROFILE_BIT_EXT, 0};
    HGLRC es = create(dc, nullptr, attrs);
    if (!es)
    {
        fprintf(stderr, "FAIL: could not create the requested OpenGL profile, error %lu\n", GetLastError());
        return 1;
    }
    wglMakeCurrent(dc, es);
    wglDeleteContext(legacy);
    bool missing = false;
#define LOAD(r, n, a) p_##n = (PFN_##n)wglGetProcAddress(#n); if (!p_##n) { fprintf(stderr, "FAIL: missing %s\n", #n); missing = true; }
    GLFUNCS(LOAD)
#undef LOAD
    if (missing)
        return 1;
    if (core)
    {
        const auto gen = reinterpret_cast<GenVertexArrays>(wglGetProcAddress("glGenVertexArrays"));
        const auto bind = reinterpret_cast<BindVertexArray>(wglGetProcAddress("glBindVertexArray"));
        if (!gen || !bind) return 1;
        GLuint vao = 0;
        gen(1, &vao);
        bind(vao);
    }
    const char* renderer = (const char*)glGetString(GL_RENDERER);
    const char* version = (const char*)glGetString(GL_VERSION);
    const char* glsl = (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION);
    printf("context: %s | %s | %s\n", renderer, version, glsl);

    GLuint fbo, color, depth;
    p_glGenFramebuffers(1, &fbo);
    p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenTextures(1, &color);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    p_glGenRenderbuffers(1, &depth);
    p_glBindRenderbuffer(GL_RENDERBUFFER, depth);
    p_glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, 64, 64);
    p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    {
        fprintf(stderr, "FAIL: framebuffer incomplete\n");
        return 1;
    }
    glViewport(0, 0, 64, 64);
    // 4x4 test texture (opaque, two grey levels) for 2D samplers, and a cube map
    unsigned char texels[4 * 4 * 4];
    for (int i = 0; i < 16; ++i)
    {
        unsigned char v = ((i ^ (i >> 2)) & 1) ? 230 : 140;
        texels[i * 4 + 0] = v; texels[i * 4 + 1] = v; texels[i * 4 + 2] = v; texels[i * 4 + 3] = 255;
    }
    GLuint tex2d, texCube;
    glGenTextures(1, &tex2d);
    glBindTexture(GL_TEXTURE_2D, tex2d);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenTextures(1, &texCube);
    glBindTexture(GL_TEXTURE_CUBE_MAP, texCube);
    for (int f = 0; f < 6; ++f)
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    GLuint tex3d = 0;
    if (auto upload = reinterpret_cast<TexImage3D>(wglGetProcAddress("glTexImage3D")))
    {
        const unsigned char first[] = {32, 96, 224, 255};
        const unsigned char second[] = {224, 64, 16, 255};
        unsigned char voxels[2 * 2 * 2 * 4];
        for (size_t i = 0; i < sizeof voxels; i += 4)
            memcpy(voxels + i, lut == 2 ? second : first, 4);
        glGenTextures(1, &tex3d);
        glBindTexture(GL_TEXTURE_3D, tex3d);
        upload(GL_TEXTURE_3D, 0, GL_RGBA, 2, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, voxels);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        if (glGetError() != GL_NO_ERROR)
        {
            glDeleteTextures(1, &tex3d);
            tex3d = 0;
        }
    }
    // one triangle that covers the whole viewport, z = 0, w = 1
    const float tri[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    GLuint vbo;
    p_glGenBuffers(1, &vbo);
    p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
    p_glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);

    std::vector<std::filesystem::path> files;
    for (auto& e : std::filesystem::directory_iterator(argv[1]))
        if (e.path().extension() == ".glsl")
            files.push_back(e.path());
    std::sort(files.begin(), files.end());
    if (limit > 0 && (int)files.size() > limit)
        files.resize(limit);
    FILE* out = fopen(argv[2], "wb");
    if (!out)
    {
        fprintf(stderr, "FAIL: cannot write %s\n", argv[2]);
        return 1;
    }
    fprintf(out, "{\"context\": {\"renderer\": %s, \"version\": %s, \"glsl\": %s}}\n", Json(renderer).c_str(),
            Json(version).c_str(), Json(glsl).c_str());
    int nvs = 0, nfs = 0, nlink = 0, ndrawn = 0, nerr = 0;
    for (auto& f : files)
    {
        std::ifstream in(f, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string ver, vlog, flog, llog;
        bool vok = false, fok = false;
        std::string vsrc = Stage(text, "VERTEX", ver), fsrc = Stage(text, "FRAGMENT", ver);
        GLuint vs = Compile(GL_VERTEX_SHADER, vsrc, vok, vlog);
        GLuint fs = Compile(GL_FRAGMENT_SHADER, fsrc, fok, flog);
        nvs += vok; nfs += fok;
        GLint linked = 0;
        long changed = -1;
        GLenum err = 0;
        unsigned char center[4]{};
        std::string unknownUniforms;
        GLuint prog = 0;
        if (vok && fok)
        {
            prog = p_glCreateProgram();
            p_glAttachShader(prog, vs);
            p_glAttachShader(prog, fs);
            p_glLinkProgram(prog);
            p_glGetProgramiv(prog, GL_LINK_STATUS, &linked);
            GLint len = 0;
            p_glGetProgramiv(prog, GL_INFO_LOG_LENGTH, &len);
            if (len > 1)
            {
                llog.assign(len, '\0');
                p_glGetProgramInfoLog(prog, len, nullptr, llog.data());
                while (!llog.empty() && llog.back() == '\0') llog.pop_back();
            }
        }
        if (linked)
        {
            nlink++;
            p_glUseProgram(prog);
            // vertex inputs: position-like from the buffer, everything else constant
            GLint na = 0;
            p_glGetProgramiv(prog, GL_ACTIVE_ATTRIBUTES, &na);
            std::vector<GLint> enabled;
            for (GLint i = 0; i < na; ++i)
            {
                char name[256]; GLint size; GLenum type;
                p_glGetActiveAttrib(prog, i, sizeof name, nullptr, &size, &type, name);
                GLint loc = p_glGetAttribLocation(prog, name);
                if (loc < 0) continue;
                if (Contains(name, "POSITION") || Contains(name, "Vertex"))
                {
                    p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
                    p_glVertexAttribPointer(loc, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
                    p_glEnableVertexAttribArray(loc);
                    enabled.push_back(loc);
                }
                else if (Contains(name, "COLOR") || Contains(name, "Color"))
                    p_glVertexAttrib4f(loc, 1, 1, 1, 1);
                else if (Contains(name, "NORMAL") || Contains(name, "Normal"))
                    p_glVertexAttrib4f(loc, 0, 0, 1, 0);
                else if (Contains(name, "TANGENT") || Contains(name, "Tangent"))
                    p_glVertexAttrib4f(loc, 1, 0, 0, 1);
                else
                    p_glVertexAttrib4f(loc, 0.5f, 0.5f, 0, 1);  // texcoords and the rest
            }
            // uniforms: matrices identity, samplers the test textures, values 1
            GLint nu = 0, unit = 0;
            p_glGetProgramiv(prog, GL_ACTIVE_UNIFORMS, &nu);
            for (GLint i = 0; i < nu; ++i)
            {
                char name[256]; GLint size; GLenum type;
                p_glGetActiveUniform(prog, i, sizeof name, nullptr, &size, &type, name);
                GLint loc = p_glGetUniformLocation(prog, name);
                if (loc < 0) continue;
                static const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                std::vector<float> ones(4 * size, 1.0f);
                if (type == GL_FLOAT_MAT4)
                {
                    std::vector<float> m; for (int k = 0; k < size; ++k) m.insert(m.end(), ident, ident + 16);
                    p_glUniformMatrix4fv(loc, size, GL_FALSE, m.data());
                }
                else if (type == GL_FLOAT_MAT3)
                {
                    const float i3[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
                    p_glUniformMatrix3fv(loc, 1, GL_FALSE, i3);
                }
                else if (type == GL_FLOAT_VEC4 && Contains(name, "hlslcc_mtx4x4"))
                    p_glUniform4fv(loc, size < 4 ? size : 4, ident);  // row vectors of a 4x4
                else if (type == GL_FLOAT_VEC4) p_glUniform4fv(loc, size, ones.data());
                else if (type == GL_FLOAT_VEC3) p_glUniform3fv(loc, size, ones.data());
                else if (type == GL_FLOAT_VEC2) p_glUniform2fv(loc, size, ones.data());
                else if (type == GL_FLOAT) p_glUniform1fv(loc, size, ones.data());
                else if (type == GL_SAMPLER_2D || type == GL_SAMPLER_2D_SHADOW)
                {
                    p_glActiveTexture(GL_TEXTURE0 + unit); glBindTexture(GL_TEXTURE_2D, tex2d);
                    p_glUniform1i(loc, unit++);
                }
                else if (type == GL_SAMPLER_CUBE)
                {
                    p_glActiveTexture(GL_TEXTURE0 + unit); glBindTexture(GL_TEXTURE_CUBE_MAP, texCube);
                    p_glUniform1i(loc, unit++);
                }
                else if (type == GL_SAMPLER_3D && tex3d)
                {
                    p_glActiveTexture(GL_TEXTURE0 + unit); glBindTexture(GL_TEXTURE_3D, tex3d);
                    p_glUniform1i(loc, unit++);
                }
                else
                {
                    if (!unknownUniforms.empty()) unknownUniforms += ",";
                    unknownUniforms += name;
                }
            }
            p_glActiveTexture(GL_TEXTURE0);
            while (glGetError()) {}
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_BLEND);
            glClearColor(1.0f, 0.0f, 1.0f, 0.0f);  // sentinel: magenta, alpha 0
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            static unsigned char px[64 * 64 * 4];
            glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
            memcpy(center, px + (32 * 64 + 32) * 4, 4);
            err = glGetError();
            changed = 0;
            for (int k = 0; k < 64 * 64; ++k)
                if (px[k * 4] != 255 || px[k * 4 + 1] != 0 || px[k * 4 + 2] != 255 || px[k * 4 + 3] != 0)
                    changed++;
            ndrawn += changed > 0;
            nerr += err != 0;
            for (GLint loc : enabled) p_glDisableVertexAttribArray(loc);
            p_glUseProgram(0);
        }
        if (prog) p_glDeleteProgram(prog);
        p_glDeleteShader(vs);
        p_glDeleteShader(fs);
        fprintf(out, "{\"program\": %s, \"version\": %s, \"vs\": %s, \"fs\": %s, \"link\": %s, \"pixels\": %ld, "
                     "\"gl_error\": %u, \"center_rgba\": [%u,%u,%u,%u], \"vs_log\": %s, \"fs_log\": %s, \"link_log\": %s, \"unhandled_uniforms\": %s}\n",
                Json(f.stem().string()).c_str(), Json(ver).c_str(), vok ? "true" : "false", fok ? "true" : "false",
                linked ? "true" : "false", changed, err, unsigned(center[0]), unsigned(center[1]),
                unsigned(center[2]), unsigned(center[3]), Json(vlog).c_str(), Json(flog).c_str(), Json(llog).c_str(),
                Json(unknownUniforms).c_str());
    }
    fclose(out);
    printf("programs %zu: vertex compiled %d, fragment compiled %d, linked %d, drew pixels %d, GL errors %d\n",
           files.size(), nvs, nfs, nlink, ndrawn, nerr);
    return 0;
}
