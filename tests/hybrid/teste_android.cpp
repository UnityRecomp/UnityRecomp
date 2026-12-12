// Hybrid architecture test library (UnityRecomp, phase 4). The project's own
// Android ARM64 code, built with the NDK, exercising what a real Android
// library needs from the platform: ELF relocations, TLS, threads, callbacks in
// both directions, files, JNI, EGL/GLES, AAudio and input events.
//
// Every ht_* export is self-checking: 0x600D on success, otherwise a code
// that names the step that failed (STEP << 8 | detail).
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <dirent.h>
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <atomic>
#include <math.h>
#include <string>
#include <vector>
#if __ANDROID_API__ >= 26
#include <aaudio/AAudio.h>
#endif

#define OK 0x600D
#define FAIL(step, detail) return (int64_t)(((step) << 8) | ((detail) & 0xFF))
#define EXPORT extern "C" __attribute__((visibility("default"), noinline))
#define TAG "UnityRecompHibrido"

// ---------------------------------------------------------------- relocations
struct Shape
{
    virtual ~Shape() {}
    virtual int64_t Area() const = 0;
};
struct Rect : Shape
{
    int64_t w, h;
    Rect(int64_t a, int64_t b) : w(a), h(b) {}
    int64_t Area() const override { return w * h; }
};
struct Circle : Shape
{
    int64_t r;
    explicit Circle(int64_t a) : r(a) {}
    int64_t Area() const override { return 3 * r * r; }
};

static int64_t Add(int64_t a, int64_t b) { return a + b; }
static int64_t Sub(int64_t a, int64_t b) { return a - b; }
static int64_t Mul(int64_t a, int64_t b) { return a * b; }
// pointer tables: R_AARCH64_RELATIVE / ABS64 relocations in .data.rel.ro
static int64_t (*const kOps[])(int64_t, int64_t) = { Add, Sub, Mul };
static const char* const kNames[] = { "zero", "um", "dois", "tres" };
static const char* const* const kNamesPtr = kNames;
static int64_t g_counter = 7;
static int64_t* g_counterPtr = &g_counter;

EXPORT int64_t ht_relocs(int64_t seed)
{
    if (kOps[0](seed, 3) != seed + 3 || kOps[1](seed, 3) != seed - 3 || kOps[2](seed, 3) != seed * 3)
        FAIL(1, 0);
    if (strcmp(kNamesPtr[2], "dois") != 0 || strlen(kNames[3]) != 4)
        FAIL(2, 0);
    *g_counterPtr += seed;
    if (g_counter != 7 + seed)
        FAIL(3, 0);
    g_counter = 7;
    Shape* s[] = { new Rect(seed, 4), new Circle(seed) };
    int64_t a = s[0]->Area() + s[1]->Area();
    for (Shape* p : s)
        delete p;
    if (a != seed * 4 + 3 * seed * seed)
        FAIL(4, 0);
    return OK;
}

// ---------------------------------------------------------------- TLS
struct TlsObj
{
    int64_t value;
    TlsObj() : value(1000) {}
    ~TlsObj() { g_destroyed.fetch_add(1); }
    static std::atomic<int> g_destroyed;
};
std::atomic<int> TlsObj::g_destroyed{ 0 };
static thread_local int64_t t_plain = 5;
static thread_local TlsObj t_obj;

struct TlsArg
{
    int64_t id, result;
};

static void* TlsThread(void* p)
{
    auto* a = static_cast<TlsArg*>(p);
    for (int i = 0; i < 1000; i++)
    {
        t_plain += a->id;
        t_obj.value += 1;
        if (i % 97 == 0)
            sched_yield();
    }
    a->result = t_plain * 10000 + t_obj.value;
    return p;
}

EXPORT int64_t ht_tls(int64_t threads)
{
    if (threads < 1 || threads > 16)
        threads = 4;
    t_plain = 5;
    pthread_t th[16];
    TlsArg args[16];
    int before = TlsObj::g_destroyed.load();
    for (int64_t i = 0; i < threads; i++)
    {
        args[i] = { i + 1, 0 };
        if (pthread_create(&th[i], nullptr, TlsThread, &args[i]) != 0)
            FAIL(1, i);
    }
    for (int64_t i = 0; i < threads; i++)
    {
        void* r = nullptr;
        if (pthread_join(th[i], &r) != 0 || r != &args[i])
            FAIL(2, i);
        // each thread starts from the initial values, untouched by the others
        int64_t want = (5 + (i + 1) * 1000) * 10000 + 2000;
        if (args[i].result != want)
            FAIL(3, i);
    }
    if (t_plain != 5)
        FAIL(4, 0);
    // the thread_local object's destructor ran once per thread
    if (TlsObj::g_destroyed.load() - before != threads)
        FAIL(5, TlsObj::g_destroyed.load() - before);
    return OK;
}

// ---------------------------------------------------------------- threads
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static std::vector<int64_t> g_queue;
static bool g_doneProducing;
static std::atomic<int64_t> g_atomicSum;

static void* Producer(void* p)
{
    int64_t n = (int64_t)(intptr_t)p;
    for (int64_t i = 1; i <= n; i++)
    {
        pthread_mutex_lock(&g_mu);
        g_queue.push_back(i);
        pthread_cond_signal(&g_cv);
        pthread_mutex_unlock(&g_mu);
        g_atomicSum.fetch_add(i, std::memory_order_relaxed);
    }
    pthread_mutex_lock(&g_mu);
    g_doneProducing = true;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return nullptr;
}

static void* Consumer(void* p)
{
    int64_t* sum = static_cast<int64_t*>(p);
    for (;;)
    {
        pthread_mutex_lock(&g_mu);
        while (g_queue.empty() && !g_doneProducing)
            pthread_cond_wait(&g_cv, &g_mu);
        if (g_queue.empty() && g_doneProducing)
        {
            pthread_mutex_unlock(&g_mu);
            break;
        }
        int64_t v = g_queue.back();
        g_queue.pop_back();
        pthread_mutex_unlock(&g_mu);
        *sum += v;
    }
    return nullptr;
}

EXPORT int64_t ht_threads(int64_t n)
{
    if (n < 10 || n > 1000000)
        n = 20000;
    g_queue.clear();
    g_doneProducing = false;
    g_atomicSum = 0;
    pthread_t prod, cons[3];
    int64_t sums[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; i++)
        if (pthread_create(&cons[i], nullptr, Consumer, &sums[i]))
            FAIL(1, i);
    if (pthread_create(&prod, nullptr, Producer, (void*)(intptr_t)n))
        FAIL(2, 0);
    pthread_join(prod, nullptr);
    for (int i = 0; i < 3; i++)
        pthread_join(cons[i], nullptr);
    int64_t want = n * (n + 1) / 2;
    if (sums[0] + sums[1] + sums[2] != want)
        FAIL(3, 0);
    if (g_atomicSum.load() != want)
        FAIL(4, 0);
    return OK;
}

// ---------------------------------------------------------------- callbacks
static int CmpDesc(const void* a, const void* b)
{
    int64_t x = *static_cast<const int64_t*>(a), y = *static_cast<const int64_t*>(b);
    return x < y ? 1 : (x > y ? -1 : 0);
}

typedef int64_t (*HostFn)(int64_t, int64_t);

EXPORT int64_t ht_callbacks(HostFn host)
{
    // guest -> host function pointer
    for (int64_t i = 0; i < 50; i++)
        if (host(i, 7) != i * 1000 + 7)
            FAIL(1, i);
    // host -> guest (qsort's comparator is guest code called by the host libc)
    int64_t v[64];
    for (int i = 0; i < 64; i++)
        v[i] = (i * 37) % 64;
    qsort(v, 64, sizeof v[0], CmpDesc);
    for (int i = 0; i < 64; i++)
        if (v[i] != 63 - i)
            FAIL(2, i);
    // pthread_once: host calls the guest routine once
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    static int onceCount = 0;
    pthread_once(&once, [] { onceCount++; });
    pthread_once(&once, [] { onceCount++; });
    if (onceCount != 1)
        FAIL(3, onceCount);
    return OK;
}

// ---------------------------------------------------------------- files
EXPORT int64_t ht_files(const char* dir)
{
    std::string base = dir;
    std::string sub = base + "/sub";
    mkdir(sub.c_str(), 0700);
    struct stat st;
    if (stat(sub.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        FAIL(1, 0);
    std::string f = sub + "/dados.bin";
    FILE* fp = fopen(f.c_str(), "wb");
    if (!fp)
        FAIL(2, 0);
    unsigned char buf[4096];
    for (int i = 0; i < 4096; i++)
        buf[i] = (unsigned char)(i * 7 + 3);
    if (fwrite(buf, 1, sizeof buf, fp) != sizeof buf)
        FAIL(3, 0);
    fclose(fp);
    if (stat(f.c_str(), &st) != 0 || st.st_size != 4096)
        FAIL(4, 0);
    fp = fopen(f.c_str(), "rb");
    if (!fp)
        FAIL(5, 0);
    fseek(fp, 1000, SEEK_SET);
    unsigned char b2[16];
    if (fread(b2, 1, 16, fp) != 16 || ftell(fp) != 1016)
        FAIL(6, 0);
    fclose(fp);
    for (int i = 0; i < 16; i++)
        if (b2[i] != (unsigned char)((1000 + i) * 7 + 3))
            FAIL(7, i);
    bool found = false;
    if (DIR* d = opendir(sub.c_str()))
    {
        while (dirent* e = readdir(d))
            if (!strcmp(e->d_name, "dados.bin") && e->d_type == DT_REG)
                found = true;
        closedir(d);
    }
    if (!found)
        FAIL(8, 0);
    std::string g = sub + "/renomeado.bin";
    if (rename(f.c_str(), g.c_str()) != 0)
        FAIL(9, 0);
    if (unlink(g.c_str()) != 0 || stat(g.c_str(), &st) == 0)
        FAIL(10, 0);
    if (rmdir(sub.c_str()) != 0)
        FAIL(11, 0);
    // the app's private storage path of a real device, mapped by the platform layer
    FILE* p = fopen("/data/data/com.unityrecomp.hibrido/files/privado.txt", "w");
    if (!p)
        FAIL(12, 0);
    fputs("dados privados\n", p);
    fclose(p);
    p = fopen("/data/data/com.unityrecomp.hibrido/files/privado.txt", "r");
    char line[64] = { 0 };
    if (!p || !fgets(line, sizeof line, p) || strcmp(line, "dados privados\n") != 0)
        FAIL(13, 0);
    fclose(p);
    unlink("/data/data/com.unityrecomp.hibrido/files/privado.txt");
    return OK;
}

// ---------------------------------------------------------------- JNI
static jint JNICALL Somar(JNIEnv*, jclass, jint a, jint b) { return a + b; }

static jstring JNICALL Eco(JNIEnv* env, jclass, jstring s)
{
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string r = std::string("eco:") + c;
    env->ReleaseStringUTFChars(s, c);
    return env->NewStringUTF(r.c_str());
}

static JavaVM* g_vm;

EXPORT jint JNI_OnLoad(JavaVM* vm, void*)
{
    g_vm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK)
        return -1;
    jclass cls = env->FindClass("dur/hibrido/Teste");
    if (!cls)
        return -2;
    static const JNINativeMethod methods[] = {
        { "somar", "(II)I", reinterpret_cast<void*>(&Somar) },
        { "eco", "(Ljava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(&Eco) },
    };
    if (env->RegisterNatives(cls, methods, 2) != 0)
        return -3;
    __android_log_print(ANDROID_LOG_INFO, TAG, "JNI_OnLoad: %d métodos nativos registrados", 2);
    return JNI_VERSION_1_6;
}

EXPORT int64_t ht_jni_call()
{
    JNIEnv* env = nullptr;
    if (!g_vm || g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK)
        FAIL(1, 0);
    jclass integer = env->FindClass("java/lang/Integer");
    jmethodID parse = integer ? env->GetStaticMethodID(integer, "parseInt", "(Ljava/lang/String;)I") : nullptr;
    if (!parse)
        FAIL(2, 0);
    jstring s = env->NewStringUTF("12345");
    jint v = env->CallStaticIntMethod(integer, parse, s);
    if (v != 12345)
        FAIL(3, 0);
    // Java -> guest native -> back: Teste.dobroDaSoma(a, b) = 2 * somar(a, b)
    jclass t = env->FindClass("dur/hibrido/Teste");
    jmethodID m = t ? env->GetStaticMethodID(t, "dobroDaSoma", "(II)I") : nullptr;
    if (!m)
        FAIL(4, 0);
    if (env->CallStaticIntMethod(t, m, 20, 22) != 84)
        FAIL(5, 0);
    jmethodID e = env->GetStaticMethodID(t, "ecoDuplo", "(Ljava/lang/String;)Ljava/lang/String;");
    jstring r = e ? (jstring)env->CallStaticObjectMethod(t, e, env->NewStringUTF("abc")) : nullptr;
    const char* rc = r ? env->GetStringUTFChars(r, nullptr) : nullptr;
    bool ok = rc && !strcmp(rc, "eco:eco:abc");
    if (rc)
        env->ReleaseStringUTFChars(r, rc);
    if (!ok)
        FAIL(6, 0);
    if (env->ExceptionCheck())
        FAIL(7, 0);
    return OK;
}

// ---------------------------------------------------------------- EGL / GLES
static GLuint Shader(GLenum type, const char* src, int64_t* err)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[512] = { 0 };
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        __android_log_print(ANDROID_LOG_ERROR, TAG, "shader: %s", log);
        *err = 1;
    }
    return s;
}

EXPORT int64_t ht_gles(int64_t w, int64_t h)
{
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    if (!eglInitialize(d, &maj, &min))
        FAIL(1, eglGetError());
    const EGLint cfgAttr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
                               EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 16,
                               EGL_NONE };
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(d, cfgAttr, &cfg, 1, &n) || n < 1)
        FAIL(2, eglGetError());
    const EGLint pb[] = { EGL_WIDTH, (EGLint)w, EGL_HEIGHT, (EGLint)h, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(d, cfg, pb);
    if (s == EGL_NO_SURFACE)
        FAIL(3, eglGetError());
    const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, ca);
    if (c == EGL_NO_CONTEXT)
        FAIL(4, eglGetError());
    if (!eglMakeCurrent(d, s, s, c))
        FAIL(5, eglGetError());
    __android_log_print(ANDROID_LOG_INFO, TAG, "GL: %s | %s", (const char*)glGetString(GL_VERSION),
                        (const char*)glGetString(GL_RENDERER));
    glViewport(0, 0, (GLsizei)w, (GLsizei)h);
    glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    unsigned char px[4] = { 0 };
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    if (abs(px[0] - 64) > 1 || abs(px[1] - 128) > 1 || abs(px[2] - 191) > 1 || px[3] != 255)
        FAIL(6, px[0]);
    const char* vs = "#version 300 es\n"
                     "layout(location = 0) in vec2 pos;\n"
                     "void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";
    const char* fs = "#version 300 es\n"
                     "precision mediump float;\n"
                     "uniform vec4 cor;\n"
                     "out vec4 frag;\n"
                     "void main() { frag = cor; }\n";
    int64_t err = 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, Shader(GL_VERTEX_SHADER, vs, &err));
    glAttachShader(p, Shader(GL_FRAGMENT_SHADER, fs, &err));
    if (err)
        FAIL(7, 0);
    glLinkProgram(p);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked)
        FAIL(8, 0);
    glUseProgram(p);
    glUniform4f(glGetUniformLocation(p, "cor"), 1.0f, 0.0f, 0.5f, 1.0f);
    // a triangle covering the lower-left half; a VBO and a VAO (GLES 3)
    const float tri[] = { -1.f, -1.f, 1.f, -1.f, -1.f, 1.f };
    GLuint vao, vbo;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    unsigned char in[4], out[4];
    glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, in);                      // inside the triangle
    glReadPixels((GLint)w - 3, (GLint)h - 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);  // outside: clear colour
    if (in[0] != 255 || in[1] != 0 || abs(in[2] - 128) > 1)
        FAIL(9, in[0]);
    if (abs(out[0] - 64) > 1 || abs(out[2] - 191) > 1)
        FAIL(10, out[0]);
    // a texture upload (glTexImage2D: 9 arguments, the last on the stack)
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    unsigned char texel[4 * 4 * 4];
    for (int i = 0; i < 64; i++)
        texel[i] = (unsigned char)(i * 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    GLenum ge = glGetError();
    if (ge != GL_NO_ERROR)
        FAIL(11, ge);
    eglSwapBuffers(d, s);
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(d, c);
    eglDestroySurface(d, s);
    return OK;
}

// ---------------------------------------------------------------- AAudio
EXPORT int64_t ht_audio(int64_t ms)
{
#if __ANDROID_API__ >= 26
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK)
        FAIL(1, 0);
    AAudioStreamBuilder_setSampleRate(b, 48000);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStream* s = nullptr;
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK)
        FAIL(2, -r);
    if (AAudioStream_getSampleRate(s) != 48000 || AAudioStream_getChannelCount(s) != 2)
        FAIL(3, 0);
    if (AAudioStream_requestStart(s) != AAUDIO_OK || AAudioStream_getState(s) != AAUDIO_STREAM_STATE_STARTED)
        FAIL(4, 0);
    const int32_t frames = (int32_t)(48 * ms), chunk = 480;
    std::vector<float> buf(chunk * 2);
    double phase = 0;
    int64_t written = 0;
    while (written < frames)
    {
        for (int i = 0; i < chunk; i++)
        {
            float v = (float)(0.2 * sin(phase));
            phase += 2 * M_PI * 440.0 / 48000.0;
            buf[2 * i] = buf[2 * i + 1] = v;
        }
        int32_t n = AAudioStream_write(s, buf.data(), chunk, 1000000000LL);
        if (n <= 0)
            FAIL(5, -n);
        written += n;
    }
    if (AAudioStream_getFramesWritten(s) != written)
        FAIL(6, 0);
    AAudioStream_requestStop(s);
    AAudioStream_close(s);
    int64_t read = AAudioStream_getFramesRead(s);
    __android_log_print(ANDROID_LOG_INFO, TAG, "AAudio: %lld quadros escritos, %lld consumidos", (long long)written,
                        (long long)read);
    if (read != written)
        FAIL(7, 0);
    return OK;
#else
    (void)ms;
    FAIL(99, 0);  // AAudio needs API 26
#endif
}

// ---------------------------------------------------------------- input
// Android input codes delivered by the host (AKEYCODE_*, AMOTION_EVENT_ACTION_*)
struct InputState
{
    int keyDown, keyUp, lastKey, touchDown, touchUp, moves, lastX, lastY;
};
static InputState g_in;

EXPORT int64_t ht_input_reset() { memset(&g_in, 0, sizeof g_in); return OK; }

EXPORT int64_t ht_input_event(int64_t kind, int64_t code, int64_t x, int64_t y)
{
    if (kind == 0)  // key: code = AKEYCODE, x = AKEY_EVENT_ACTION
    {
        if (x == 0) g_in.keyDown++;
        else g_in.keyUp++;
        g_in.lastKey = (int)code;
    }
    else  // motion: code = AMOTION_EVENT_ACTION
    {
        if (code == 0) g_in.touchDown++;
        else if (code == 1) g_in.touchUp++;
        else if (code == 2) g_in.moves++;
        g_in.lastX = (int)x;
        g_in.lastY = (int)y;
    }
    return OK;
}

EXPORT int64_t ht_input_result(int64_t wantKey, int64_t wantX, int64_t wantY)
{
    if (g_in.keyDown != 1 || g_in.keyUp != 1)
        FAIL(1, g_in.keyDown * 16 + g_in.keyUp);
    if (g_in.lastKey != wantKey)
        FAIL(2, g_in.lastKey);
    if (g_in.touchDown != 1 || g_in.touchUp != 1 || g_in.moves < 1)
        FAIL(3, g_in.moves);
    if (g_in.lastX != wantX || g_in.lastY != wantY)
        FAIL(4, 0);
    return OK;
}
