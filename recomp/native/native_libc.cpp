// libc (bionic), pthread and libm functions a native module imports, bound by
// name to the host's equivalents. Values cross with bionic's conventions:
// errno numbers are Linux's, long is 64 bits, struct stat has the arm64
// layout, paths may be Android paths (mapped like recomp/jni/android_natives.cpp).
// A symbol not listed here stays unbound; calling it stops with its name.
#define _CRT_RAND_S  // rand_s (rand of bionic, RAND_MAX 0x7fffffff)
#include "recomp_native_module.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <ctime>
#include <direct.h>
#include <io.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#include <fcntl.h>
#include <share.h>
#include <thread>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")

#include "host_path.h"
#include "native_adapter.h"

namespace recomp
{
    namespace
    {
        using native::N;

        // ---- errno (Linux numbering) ------------------------------------------
        thread_local int t_errno;
        int* Errno() { return &t_errno; }

        // MSVC CRT errno -> Linux errno (1-34 are the same numbers)
        int LinuxErrno(int e)
        {
            switch (e)
            {
            case 36: return 35;   // EDEADLK
            case 38: return 36;   // ENAMETOOLONG
            case 39: return 37;   // ENOLCK
            case 40: return 38;   // ENOSYS
            case 41: return 39;   // ENOTEMPTY
            case 42: return 84;   // EILSEQ
            case 0: return 0;
            default: return e <= 34 ? e : 5;  // EIO
            }
        }

        int WindowsErrno(int e)
        {
            switch (e)
            {
            case 35: return 36;
            case 36: return 38;
            case 37: return 39;
            case 38: return 40;
            case 39: return 41;
            case 84: return 42;
            default: return e <= 34 ? e : -1;
            }
        }

        void SetErrnoFromCrt() { t_errno = LinuxErrno(errno); }

        const char* Strerror(int32_t e)
        {
            static thread_local char buf[96];
            int w = WindowsErrno(e);
            if (e == 0)
                return "Success";
            if (w > 0)
            {
                strerror_s(buf, sizeof buf, w);
                return buf;
            }
            snprintf(buf, sizeof buf, "Unknown error %d", e);
            return buf;
        }

        int32_t StrerrorR(int32_t e, char* buf, size_t n)  // POSIX (bionic) strerror_r
        {
            if (!buf || !n)
                return 34;  // ERANGE
            const char* s = Strerror(e);
            size_t len = strlen(s);
            if (len >= n)
            {
                memcpy(buf, s, n - 1);
                buf[n - 1] = 0;
                return 34;
            }
            memcpy(buf, s, len + 1);
            return 0;
        }

        // ---- process -----------------------------------------------------------
        [[noreturn]] void Abort() { NativeFatal("abort() called by the library"); }
        [[noreturn]] void Exit(int32_t code) { NativeFatal("exit(%d) called by the library", code); }
        [[noreturn]] void StackChkFail() { NativeFatal("__stack_chk_fail: stack corruption detected in translated code"); }
        [[noreturn]] void Assert2(const char* file, int32_t line, const char* fn, const char* expr)
        {
            NativeFatal("assertion \"%s\" failed: %s:%d (%s)", expr ? expr : "?", file ? file : "?", line, fn ? fn : "?");
        }

        struct AtExit
        {
            uint64_t fn, arg, dso;
        };
        std::mutex g_atExitLock;
        std::vector<AtExit> g_atExit;
        // Destructors of static objects: kept as the Android linker keeps them
        // (run by exit() or dlclose(), neither of which the game reaches).
        int32_t CxaAtexit(uint64_t fn, uint64_t arg, uint64_t dso)
        {
            std::lock_guard<std::mutex> g(g_atExitLock);
            g_atExit.push_back({ fn, arg, dso });
            return 0;
        }

        const char* Getenv(const char* name) { return getenv(name); }

        // ---- memory and strings ------------------------------------------------
        void* Malloc(size_t n) { return malloc(n); }
        void* Calloc(size_t a, size_t b) { return calloc(a, b); }
        void* Realloc(void* p, size_t n) { return realloc(p, n); }
        void Free(void* p) { free(p); }
        // the blocks must be released by free(): the CRT heap aligns to 16, so
        // larger alignments cannot be honoured (ENOMEM, logged once)
        int32_t PosixMemalign(void** out, size_t align, size_t n)
        {
            if (!align || (align & (align - 1)) || align % sizeof(void*))
                return 22;  // EINVAL
            if (align > 16)
            {
                static std::once_flag once;
                std::call_once(once, [&] { NativeLog("posix_memalign: alinhamento %zu > 16 não suportado (ENOMEM)", align); });
                return 12;
            }
            void* p = malloc(n ? n : 1);
            if (!p)
                return 12;
            *out = p;
            return 0;
        }
        void* Memalign(size_t align, size_t n)
        {
            void* p = nullptr;
            return PosixMemalign(&p, align < sizeof(void*) ? sizeof(void*) : align, n) ? nullptr : p;
        }
        void* Memcpy(void* d, const void* s, size_t n) { return memcpy(d, s, n); }
        void* Memmove(void* d, const void* s, size_t n) { return memmove(d, s, n); }
        void* Memset(void* d, int32_t v, size_t n) { return memset(d, v, n); }
        int32_t Memcmp(const void* a, const void* b, size_t n) { return memcmp(a, b, n); }
        const void* Memchr(const void* s, int32_t c, size_t n) { return memchr(s, c, n); }
        size_t Strlen(const char* s) { return strlen(s); }
        int32_t Strcmp(const char* a, const char* b) { return strcmp(a, b); }
        int32_t Strncmp(const char* a, const char* b, size_t n) { return strncmp(a, b, n); }
        int32_t Strncasecmp(const char* a, const char* b, size_t n) { return _strnicmp(a, b, n); }
        char* Strcpy(char* d, const char* s) { return strcpy(d, s); }
        char* Strncpy(char* d, const char* s, size_t n) { return strncpy(d, s, n); }
        const char* Strchr(const char* s, int32_t c) { return strchr(s, c); }
        const char* Strrchr(const char* s, int32_t c) { return strrchr(s, c); }
        const char* Strstr(const char* a, const char* b) { return strstr(a, b); }
        int64_t Strtol(const char* s, char** e, int32_t b) { return strtoll(s, e, b); }  // long is 64-bit
        uint64_t Strtoul(const char* s, char** e, int32_t b) { return strtoull(s, e, b); }
        double Strtod(const char* s, char** e) { return strtod(s, e); }
        float Strtof(const char* s, char** e) { return strtof(s, e); }

        // bionic <ctype.h>: isprint & co. are functions; _ctype_ is the table
        // behind the macros (flags _U 1, _L 2, _N 4, _S 8, _P 0x10, _C 0x20, _X 0x40, _B 0x80)
        int32_t Isprint(int32_t c) { return c >= 0x20 && c < 0x7f; }
        int32_t Isdigit(int32_t c) { return c >= '0' && c <= '9'; }
        int32_t Tolower(int32_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
        int32_t Toupper(int32_t c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
        char g_ctypeTable[257];
        const char* g_ctype = [] {
            for (int c = 0; c < 256; c++)
            {
                char f = 0;
                if (c >= 'A' && c <= 'Z') f |= 0x01 | (c <= 'F' ? 0x40 : 0);
                if (c >= 'a' && c <= 'z') f |= 0x02 | (c <= 'f' ? 0x40 : 0);
                if (c >= '0' && c <= '9') f |= 0x04 | 0x40;
                if (c == ' ' || (c >= '\t' && c <= '\r')) f |= 0x08;
                if (c > 0x20 && c < 0x7f && !(f & 0x07)) f |= 0x10;
                if (c < 0x20 || c == 0x7f) f |= 0x20;
                if (c == ' ') f |= 0x80;
                g_ctypeTable[c + 1] = f;
            }
            return static_cast<const char*>(g_ctypeTable);
        }();

        // wide characters: wchar_t is 32-bit on Android; only single-byte code here
        int32_t Wctob(uint32_t c) { return c < 0x80 ? int32_t(c) : -1; }
        uint32_t Btowc(int32_t c) { return c >= 0 && c < 0x80 ? uint32_t(c) : 0xFFFFFFFFu; }
        // bionic wctype_t: an index into its class table ("alnum" = 1 ... "xdigit" = 12)
        uint64_t Wctype(const char* name)
        {
            static const char* kNames[] = { "alnum", "alpha", "blank", "cntrl", "digit", "graph", "lower",
                                            "print", "punct", "space", "upper", "xdigit" };
            for (int i = 0; i < 12; i++)
                if (name && strcmp(name, kNames[i]) == 0)
                    return uint64_t(i + 1);
            return 0;
        }

        // ---- paths ---------------------------------------------------------------
        std::wstring Wide(const char* s)
        {
            int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
            std::wstring w(n > 0 ? n - 1 : 0, L'\0');
            if (n > 1)
                MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
            return w;
        }

        bool UnderRoot(const std::string& p, const std::string& root, std::string& rest)
        {
            if (p.compare(0, root.size(), root) != 0 || (p.size() > root.size() && p[root.size()] != '/'))
                return false;
            rest = p.substr(root.size());
            return true;
        }

        bool UnderNumbered(const std::string& p, const std::string& head, std::string& rest)
        {
            if (p.compare(0, head.size(), head) != 0)
                return false;
            size_t j = head.size();
            while (j < p.size() && p[j] >= '0' && p[j] <= '9')
                j++;
            if (j == head.size() || (j < p.size() && p[j] != '/'))
                return false;
            rest = p.substr(j);
            return true;
        }

        // Android absolute paths of the app's storage -> the isolated Android data
        // folder of the Android host (ANDROID_DATA / EXTERNAL_STORAGE set by jvm_host.cpp)
        std::wstring HostPathOf(const char* path)
        {
            std::string p = HostPath(path);
            // The game hands the library Windows paths (Application.persistentDataPath
            // "C:/Users/..."), which POSIX path code splits into components: the first
            // one, a bare drive "C:", is that path's root, not Windows' drive-relative
            // "current directory of C:". Walking such a path (stat/mkdir of each
            // prefix, as filesystem::create_directories does) needs it as the root.
            if (p.size() == 2 && p[1] == ':' && isalpha(static_cast<unsigned char>(p[0])))
                p += '/';
            if (p.empty() || p[0] != '/')
                return Wide(p.c_str());
            const char* data = getenv("ANDROID_DATA");
            const char* ext = getenv("EXTERNAL_STORAGE");
            std::string rest;
            if (data && *data)
            {
                std::string tail;
                if (UnderRoot(p, "/data/data", rest) || UnderNumbered(p, "/data/user/", rest) ||
                    UnderNumbered(p, "/data/user_de/", rest))
                {
                    // drop the package component
                    size_t s = rest.find('/', 1);
                    tail = s == std::string::npos ? "" : rest.substr(s);
                    return Wide((std::string(data) + "\\data" + tail).c_str());
                }
                if (ext && *ext &&
                    (UnderNumbered(p, "/storage/emulated/", rest) || UnderRoot(p, "/storage/self/primary", rest) ||
                     UnderRoot(p, "/sdcard", rest) || UnderRoot(p, "/mnt/sdcard", rest)))
                    return Wide((std::string(ext) + rest).c_str());
                if (UnderRoot(p, "/data", rest))
                    return Wide((std::string(data) + rest).c_str());
            }
            return Wide(p.c_str());
        }

        // ---- stdio ----------------------------------------------------------------
        // bionic's FILE is 152 bytes on arm64; __sF holds stdin, stdout, stderr
        alignas(16) uint8_t g_sF[3 * 152];

        std::mutex g_filesLock;
        std::unordered_set<FILE*> g_files;

        FILE* HostFile(FILE* f)
        {
            auto* p = reinterpret_cast<uint8_t*>(f);
            if (p == g_sF) return stdin;
            if (p == g_sF + 152) return stdout;
            if (p == g_sF + 304) return stderr;
            std::lock_guard<std::mutex> g(g_filesLock);
            if (g_files.count(f))
                return f;
            t_errno = 9;  // EBADF
            return nullptr;
        }

        FILE* Fopen(const char* path, const char* mode)
        {
            if (!path || !mode)
            {
                t_errno = 22;
                return nullptr;
            }
            std::wstring m = Wide(mode);
            if (m.find(L'b') == std::wstring::npos)
                m += L'b';  // POSIX has no text mode
            FILE* f = nullptr;
            std::wstring host = HostPathOf(path);
            if (_wfopen_s(&f, host.c_str(), m.c_str()) != 0 || !f)
            {
                SetErrnoFromCrt();
                return nullptr;
            }
            std::lock_guard<std::mutex> g(g_filesLock);
            g_files.insert(f);
            return f;
        }

        int32_t Fclose(FILE* f)
        {
            FILE* h = HostFile(f);
            if (!h)
                return EOF;
            {
                std::lock_guard<std::mutex> g(g_filesLock);
                g_files.erase(h);
            }
            return fclose(h);
        }

        size_t Fread(void* p, size_t s, size_t n, FILE* f) { FILE* h = HostFile(f); return h ? fread(p, s, n, h) : 0; }
        size_t Fwrite(const void* p, size_t s, size_t n, FILE* f) { FILE* h = HostFile(f); return h ? fwrite(p, s, n, h) : 0; }
        int32_t Fseek(FILE* f, int64_t o, int32_t w) { FILE* h = HostFile(f); return h ? _fseeki64(h, o, w) : -1; }
        int64_t Ftell(FILE* f) { FILE* h = HostFile(f); return h ? _ftelli64(h) : -1; }
        int32_t Fflush(FILE* f) { if (!f) return fflush(nullptr); FILE* h = HostFile(f); return h ? fflush(h) : EOF; }
        int32_t Feof(FILE* f) { FILE* h = HostFile(f); return h ? feof(h) : 0; }
        int32_t Ferror(FILE* f) { FILE* h = HostFile(f); return h ? ferror(h) : 1; }
        int32_t Fputs(const char* s, FILE* f) { FILE* h = HostFile(f); return h ? fputs(s, h) : EOF; }
        int32_t Fputc(int32_t c, FILE* f) { FILE* h = HostFile(f); return h ? fputc(c, h) : EOF; }
        char* Fgets(char* s, int32_t n, FILE* f) { FILE* h = HostFile(f); return h ? fgets(s, n, h) : nullptr; }

        // ---- files ----------------------------------------------------------------
        // the first failures of path calls, for diagnostics
        void LogPathFailure(const char* call, const char* path)
        {
            static std::atomic<int> logged{0};
            if (logged.fetch_add(1) < 64)
                NativeLog("%s(\"%s\") failed: errno %d", call, path ? path : "(null)", int(t_errno));
        }

        // struct stat of arm64 Linux / bionic (128 bytes)
        struct GuestStat
        {
            uint64_t st_dev, st_ino;
            uint32_t st_mode, st_nlink, st_uid, st_gid;
            uint64_t st_rdev, pad1;
            int64_t st_size;
            int32_t st_blksize, pad2;
            int64_t st_blocks;
            int64_t st_atime_, st_atime_nsec, st_mtime_, st_mtime_nsec, st_ctime_, st_ctime_nsec;
            uint32_t unused4, unused5;
        };
        static_assert(sizeof(GuestStat) == 128, "bionic arm64 struct stat");

        int32_t Stat(const char* path, GuestStat* st)
        {
            if (!path || !st)
            {
                t_errno = 14;  // EFAULT
                return -1;
            }
            struct _stat64 s;
            std::wstring host = HostPathOf(path);
            // _wstat64 refuses a trailing separator on a directory
            while (host.size() > 3 && (host.back() == L'/' || host.back() == L'\\'))
                host.pop_back();
            if (_wstat64(host.c_str(), &s) != 0)
            {
                SetErrnoFromCrt();
                if (t_errno != 2)  // ENOENT is the ordinary "does it exist" answer
                    LogPathFailure("stat", path);
                return -1;
            }
            memset(st, 0, sizeof *st);
            bool dir = (s.st_mode & _S_IFDIR) != 0;
            bool writable = (s.st_mode & _S_IWRITE) != 0;
            st->st_dev = s.st_dev;
            st->st_ino = s.st_ino;
            st->st_mode = dir ? (0040000 | (writable ? 0755 : 0555)) : (0100000 | (writable ? 0644 : 0444));
            st->st_nlink = 1;
            st->st_size = dir ? 4096 : s.st_size;
            st->st_blksize = 4096;
            st->st_blocks = (st->st_size + 511) / 512;
            st->st_atime_ = s.st_atime;
            st->st_mtime_ = s.st_mtime;
            st->st_ctime_ = s.st_ctime;
            return 0;
        }

        int32_t Mkdir(const char* path, uint32_t)
        {
            if (_wmkdir(HostPathOf(path).c_str()) != 0)
            {
                SetErrnoFromCrt();
                LogPathFailure("mkdir", path);
                return -1;
            }
            return 0;
        }

        int32_t Remove(const char* path)
        {
            std::wstring h = HostPathOf(path);
            if (_wremove(h.c_str()) == 0 || _wrmdir(h.c_str()) == 0)
                return 0;
            SetErrnoFromCrt();
            return -1;
        }

        int32_t Rename(const char* a, const char* b)
        {
            std::wstring ha = HostPathOf(a), hb = HostPathOf(b);
            // POSIX rename replaces the target
            if (MoveFileExW(ha.c_str(), hb.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
                return 0;
            t_errno = GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND ? 2 : 13;
            return -1;
        }

        // ---- time -------------------------------------------------------------------
        int64_t Time(int64_t* t)
        {
            int64_t v = _time64(nullptr);
            if (t)
                *t = v;
            return v;
        }

        struct GuestTimeval
        {
            int64_t sec, usec;
        };

        int32_t Gettimeofday(GuestTimeval* tv, void*)
        {
            FILETIME ft;
            GetSystemTimePreciseAsFileTime(&ft);
            uint64_t t = (uint64_t(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10 - 11644473600000000ull;
            if (tv)
            {
                tv->sec = int64_t(t / 1000000);
                tv->usec = int64_t(t % 1000000);
            }
            return 0;
        }

        // ---- pthread (bionic layouts, state kept in the guest objects) --------------
        // pthread_mutex_t (40 bytes, zero = PTHREAD_MUTEX_INITIALIZER): the first
        // 8 bytes point to a host recursive lock created on first use.
        std::mutex g_mutexCreate;

        std::recursive_mutex* MutexOf(void* m)
        {
            auto* slot = reinterpret_cast<std::atomic<std::recursive_mutex*>*>(m);
            std::recursive_mutex* r = slot->load(std::memory_order_acquire);
            if (r)
                return r;
            std::lock_guard<std::mutex> g(g_mutexCreate);
            r = slot->load(std::memory_order_acquire);
            if (!r)
            {
                r = new std::recursive_mutex;
                slot->store(r, std::memory_order_release);
            }
            return r;
        }

        int32_t MutexInit(void* m, const void*)
        {
            memset(m, 0, 40);
            return 0;
        }
        int32_t MutexLock(void* m) { MutexOf(m)->lock(); return 0; }
        int32_t MutexTrylock(void* m) { return MutexOf(m)->try_lock() ? 0 : 16; }  // EBUSY
        int32_t MutexUnlock(void* m) { MutexOf(m)->unlock(); return 0; }
        int32_t MutexDestroy(void* m)
        {
            auto* slot = reinterpret_cast<std::atomic<std::recursive_mutex*>*>(m);
            delete slot->exchange(nullptr);
            return 0;
        }

        // pthread_once_t: int, 0 = not run
        std::recursive_mutex g_onceLock;

        void CallGuest0(uint64_t fn)
        {
            Ctx c{};
            uint64_t guest = fn - g_imageBase;
            if (!RunGuestAt(guest, c))
                NativeFatal("pthread_once routine 0x%llx is not translated", static_cast<unsigned long long>(guest));
        }

        int32_t PthreadOnce(int32_t* once, uint64_t routine)
        {
            auto* state = reinterpret_cast<std::atomic<int32_t>*>(once);
            if (state->load(std::memory_order_acquire) == 2)
                return 0;
            std::lock_guard<std::recursive_mutex> g(g_onceLock);
            if (state->load(std::memory_order_acquire) == 0)
            {
                state->store(1);
                CallGuest0(routine);
                state->store(2, std::memory_order_release);
            }
            return 0;
        }

        // pthread_key_t: int; values per thread
        constexpr int kKeys = 128;
        std::mutex g_keyLock;
        bool g_keyUsed[kKeys];
        thread_local void* t_keyValues[kKeys];

        int32_t KeyCreate(int32_t* key, uint64_t)
        {
            std::lock_guard<std::mutex> g(g_keyLock);
            for (int i = 0; i < kKeys; i++)
                if (!g_keyUsed[i])
                {
                    g_keyUsed[i] = true;
                    *key = i;
                    return 0;
                }
            return 11;  // EAGAIN
        }
        int32_t KeyDelete(int32_t key)
        {
            std::lock_guard<std::mutex> g(g_keyLock);
            if (key < 0 || key >= kKeys || !g_keyUsed[key])
                return 22;
            g_keyUsed[key] = false;
            return 0;
        }
        void* GetSpecific(int32_t key) { return key >= 0 && key < kKeys ? t_keyValues[key] : nullptr; }
        int32_t SetSpecific(int32_t key, void* v)
        {
            if (key < 0 || key >= kKeys)
                return 22;
            t_keyValues[key] = v;
            return 0;
        }

        // ---- libm ---------------------------------------------------------------------
        double Floor(double x) { return std::floor(x); }
        double Ceil(double x) { return std::ceil(x); }
        double Trunc(double x) { return std::trunc(x); }
        double Fmod(double x, double y) { return std::fmod(x, y); }
        double Pow(double x, double y) { return std::pow(x, y); }
        double Sqrt(double x) { return std::sqrt(x); }
        double Exp(double x) { return std::exp(x); }
        double Log(double x) { return std::log(x); }
        double Log10(double x) { return std::log10(x); }
        double Ldexp(double x, int32_t e) { return std::ldexp(x, e); }
        double Frexp(double x, int32_t* e) { return std::frexp(x, e); }
        double Modf(double x, double* i) { return std::modf(x, i); }
        double Sin(double x) { return std::sin(x); }
        double Cos(double x) { return std::cos(x); }
        double Tan(double x) { return std::tan(x); }

        // ---- printf family ------------------------------------------------------------
        int32_t Vsnprintf(char* buf, size_t n, const char* fmt, uint64_t va)
        {
            GuestArgs a = GuestArgs::FromVaList(va);
            size_t need = 0;
            return FormatGuest(buf, n, fmt, a, &need);
        }

        int32_t Vsprintf(char* buf, const char* fmt, uint64_t va)
        {
            GuestArgs a = GuestArgs::FromVaList(va);
            size_t need = 0;
            return FormatGuest(buf, size_t(INT32_MAX), fmt, a, &need);
        }

        void HSnprintf(Ctx& c)
        {
            native::Enter(c);
            GuestArgs a = GuestArgs::FromRegisters(c, 3, 0);
            size_t need = 0;
            c.x[0] = uint64_t(int64_t(FormatGuest(reinterpret_cast<char*>(c.x[0]), c.x[1],
                                                  reinterpret_cast<const char*>(c.x[2]), a, &need)));
        }

        void HSprintf(Ctx& c)
        {
            native::Enter(c);
            GuestArgs a = GuestArgs::FromRegisters(c, 2, 0);
            size_t need = 0;
            c.x[0] = uint64_t(int64_t(FormatGuest(reinterpret_cast<char*>(c.x[0]), size_t(INT32_MAX),
                                                  reinterpret_cast<const char*>(c.x[1]), a, &need)));
        }

        int32_t WriteFormatted(FILE* f, const char* fmt, const GuestArgs& start)
        {
            FILE* h = HostFile(f);
            if (!h)
                return -1;
            GuestArgs a = start;
            size_t need = 0;
            char small[1024];
            int n = FormatGuest(small, sizeof small, fmt, a, &need);
            if (n < 0)
                return n;
            if (need < sizeof small)
                return int32_t(fwrite(small, 1, need, h));
            std::vector<char> big(need + 1);
            a = start;
            FormatGuest(big.data(), big.size(), fmt, a, &need);
            return int32_t(fwrite(big.data(), 1, need, h));
        }

        void HFprintf(Ctx& c)
        {
            native::Enter(c);
            GuestArgs a = GuestArgs::FromRegisters(c, 2, 0);
            c.x[0] = uint64_t(int64_t(WriteFormatted(reinterpret_cast<FILE*>(c.x[0]), reinterpret_cast<const char*>(c.x[1]), a)));
        }

        void HPrintf(Ctx& c)
        {
            native::Enter(c);
            GuestArgs a = GuestArgs::FromRegisters(c, 1, 0);
            c.x[0] = uint64_t(int64_t(WriteFormatted(reinterpret_cast<FILE*>(g_sF + 152), reinterpret_cast<const char*>(c.x[0]), a)));
        }

        int32_t Vfprintf(FILE* f, const char* fmt, uint64_t va)
        {
            return WriteFormatted(f, fmt, GuestArgs::FromVaList(va));
        }

        // ---- POSIX descriptors: files, directories, sockets ------------------------
        // The guest's file descriptors (0-2 are the standard streams). Each call
        // performs the real operation on the host: files and directories through
        // HostPathOf (an Android path the host does not have, such as /proc/self/maps,
        // fails with ENOENT as it would on a system without it), sockets through
        // Winsock. Nothing answers in place of the host.
        struct GuestFd
        {
            int crt = -1;                    // CRT descriptor of a file
            SOCKET sock = INVALID_SOCKET;    // a socket
            bool dir = false;                // a directory, read with getdents64
            bool random = false;             // /dev/urandom, /dev/random: the system RNG
            std::string path;                // the guest's path (openat relative to a directory)
            std::vector<std::pair<std::string, bool>> entries;  // directory: name, is a directory
            size_t next = 0;
        };
        std::mutex g_fdLock;
        std::unordered_map<int32_t, GuestFd> g_fds;

        int32_t NewFd(GuestFd&& f)
        {
            std::lock_guard<std::mutex> g(g_fdLock);
            int32_t n = 3;
            while (g_fds.count(n))
                n++;  // POSIX: the lowest free descriptor
            g_fds[n] = std::move(f);
            return n;
        }

        bool LookupFd(int32_t fd, int& crt, SOCKET& sock, bool& dir)
        {
            if (fd >= 0 && fd <= 2)
            {
                crt = fd, sock = INVALID_SOCKET, dir = false;
                return true;
            }
            std::lock_guard<std::mutex> g(g_fdLock);
            auto it = g_fds.find(fd);
            if (it == g_fds.end())
            {
                t_errno = 9;  // EBADF
                return false;
            }
            crt = it->second.crt, sock = it->second.sock, dir = it->second.dir;
            return true;
        }

        std::string Utf8(const std::wstring& w)
        {
            if (w.empty())
                return {};
            int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
            std::string s(size_t(n), '\0');
            WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), &s[0], n, nullptr, nullptr);
            return s;
        }

        std::atomic<int> g_posixLogs{0};
        void PosixLog(const char* what, const char* detail, int64_t result)
        {
            if (g_posixLogs.fetch_add(1) < 400)
                NativeLog("posix: %s %s -> %lld%s", what, detail ? detail : "", static_cast<long long>(result),
                          result < 0 ? (" (errno " + std::to_string(t_errno) + ")").c_str() : "");
        }

        constexpr int32_t kAtFdcwd = -100;

        int32_t OpenAt(int32_t dirfd, const char* path, int32_t flags, uint32_t mode)
        {
            if (!path)
            {
                t_errno = 14;
                return -1;
            }
            std::string guestPath = path;
            if (path[0] != '/' && dirfd != kAtFdcwd)
            {
                std::lock_guard<std::mutex> g(g_fdLock);
                auto it = g_fds.find(dirfd);
                if (it == g_fds.end() || !it->second.dir)
                {
                    t_errno = it == g_fds.end() ? 9 : 20;  // EBADF / ENOTDIR
                    return -1;
                }
                guestPath = it->second.path + "/" + path;
            }
            // Android's random devices: the host's equivalent is the system RNG
            // (BCryptGenRandom); reads return real random bytes, writes are refused
            if (guestPath == "/dev/urandom" || guestPath == "/dev/random")
            {
                if ((flags & 3) != 0)
                {
                    t_errno = 13;  // EACCES: an app cannot feed the kernel pool
                    PosixLog("open", path, -1);
                    return -1;
                }
                GuestFd f;
                f.random = true;
                f.path = guestPath;
                int32_t r = NewFd(std::move(f));
                PosixLog("open", path, r);
                return r;
            }
            std::wstring host = HostPathOf(guestPath.c_str());
            while (host.size() > 3 && (host.back() == L'/' || host.back() == L'\\'))
                host.pop_back();
            DWORD attr = GetFileAttributesW(host.c_str());
            bool isDir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
            int32_t result;
            if ((flags & 040000) && !isDir)  // O_DIRECTORY (arm64)
            {
                t_errno = attr == INVALID_FILE_ATTRIBUTES ? 2 : 20;
                result = -1;
            }
            else if (isDir)
            {
                if (flags & 3)
                {
                    t_errno = 21;  // EISDIR
                    result = -1;
                }
                else
                {
                    GuestFd f;
                    f.dir = true;
                    f.path = guestPath;
                    f.entries = { { ".", true }, { "..", true } };
                    WIN32_FIND_DATAW d;
                    HANDLE h = FindFirstFileW((host + L"\\*").c_str(), &d);
                    if (h != INVALID_HANDLE_VALUE)
                    {
                        do
                        {
                            std::wstring n = d.cFileName;
                            if (n != L"." && n != L"..")
                                f.entries.push_back({ Utf8(n), (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 });
                        } while (FindNextFileW(h, &d));
                        FindClose(h);
                    }
                    result = NewFd(std::move(f));
                }
            }
            else
            {
                int o = _O_BINARY | _O_NOINHERIT;
                o |= (flags & 3) == 0 ? _O_RDONLY : (flags & 3) == 1 ? _O_WRONLY : _O_RDWR;
                if (flags & 0100) o |= _O_CREAT;
                if (flags & 0200) o |= _O_EXCL;
                if (flags & 01000) o |= _O_TRUNC;
                if (flags & 02000) o |= _O_APPEND;
                int fd = -1;
                errno_t e = _wsopen_s(&fd, host.c_str(), o, _SH_DENYNO, (mode & 0222) ? (_S_IREAD | _S_IWRITE) : _S_IREAD);
                if (e != 0)
                {
                    t_errno = LinuxErrno(e);
                    result = -1;
                }
                else
                {
                    GuestFd f;
                    f.crt = fd;
                    f.path = guestPath;
                    result = NewFd(std::move(f));
                }
            }
            PosixLog("open", guestPath.c_str(), result);
            return result;
        }

        int32_t Open(const char* path, int32_t flags, uint32_t mode) { return OpenAt(kAtFdcwd, path, flags, mode); }

        int SocketErrno(int wsa)
        {
            switch (wsa)
            {
            case WSAEWOULDBLOCK: return 11;      // EAGAIN
            case WSAEINPROGRESS: return 115;
            case WSAEALREADY: return 114;
            case WSAENOTSOCK: return 88;
            case WSAEDESTADDRREQ: return 89;
            case WSAEMSGSIZE: return 90;
            case WSAEPROTOTYPE: return 91;
            case WSAENOPROTOOPT: return 92;
            case WSAEPROTONOSUPPORT: return 93;
            case WSAEOPNOTSUPP: return 95;
            case WSAEAFNOSUPPORT: return 97;
            case WSAEADDRINUSE: return 98;
            case WSAEADDRNOTAVAIL: return 99;
            case WSAENETDOWN: return 100;
            case WSAENETUNREACH: return 101;
            case WSAECONNABORTED: return 103;
            case WSAECONNRESET: return 104;
            case WSAENOBUFS: return 105;
            case WSAEISCONN: return 106;
            case WSAENOTCONN: return 107;
            case WSAETIMEDOUT: return 110;
            case WSAECONNREFUSED: return 111;
            case WSAEHOSTDOWN: return 112;
            case WSAEHOSTUNREACH: return 113;
            case WSAEINVAL: return 22;
            case WSAEFAULT: return 14;
            case WSAEACCES: return 13;
            case WSAEMFILE: return 24;
            default: return 5;  // EIO
            }
        }

        int64_t Read(int32_t fd, void* buf, uint64_t n)
        {
            {
                std::lock_guard<std::mutex> g(g_fdLock);
                auto it = g_fds.find(fd);
                if (it != g_fds.end() && it->second.random)
                {
                    ULONG chunk = ULONG(n > 0x7fffffffull ? 0x7fffffffull : n);
                    if (chunk && BCryptGenRandom(nullptr, static_cast<PUCHAR>(buf), chunk,
                                                 BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
                    {
                        t_errno = 5;  // EIO
                        return -1;
                    }
                    return int64_t(chunk);
                }
            }
            int crt;
            SOCKET s;
            bool dir;
            if (!LookupFd(fd, crt, s, dir))
                return -1;
            if (dir)
            {
                t_errno = 21;
                return -1;
            }
            int chunk = int(n > 0x7fffffffull ? 0x7fffffffull : n);
            if (s != INVALID_SOCKET)
            {
                int r = recv(s, static_cast<char*>(buf), chunk, 0);
                if (r == SOCKET_ERROR)
                {
                    t_errno = SocketErrno(WSAGetLastError());
                    return -1;
                }
                return r;
            }
            int r = _read(crt, buf, unsigned(chunk));
            if (r < 0)
            {
                SetErrnoFromCrt();
                return -1;
            }
            return r;
        }

        int64_t Write(int32_t fd, const void* buf, uint64_t n)
        {
            int crt;
            SOCKET s;
            bool dir;
            if (!LookupFd(fd, crt, s, dir))
                return -1;
            if (dir)
            {
                t_errno = 21;
                return -1;
            }
            int chunk = int(n > 0x7fffffffull ? 0x7fffffffull : n);
            if (s != INVALID_SOCKET)
            {
                int r = send(s, static_cast<const char*>(buf), chunk, 0);
                if (r == SOCKET_ERROR)
                {
                    t_errno = SocketErrno(WSAGetLastError());
                    return -1;
                }
                return r;
            }
            int r = _write(crt, buf, unsigned(chunk));
            if (r < 0)
            {
                SetErrnoFromCrt();
                return -1;
            }
            return r;
        }

        int32_t Close(int32_t fd)
        {
            GuestFd f;
            {
                std::lock_guard<std::mutex> g(g_fdLock);
                auto it = g_fds.find(fd);
                if (it == g_fds.end())
                {
                    t_errno = 9;
                    return -1;
                }
                f = std::move(it->second);
                g_fds.erase(it);
            }
            if (f.sock != INVALID_SOCKET)
                closesocket(f.sock);
            else if (f.crt >= 0)
                _close(f.crt);
            return 0;
        }

        int64_t Lseek(int32_t fd, int64_t off, int32_t whence)
        {
            {
                std::lock_guard<std::mutex> g(g_fdLock);
                auto it = g_fds.find(fd);
                if (it != g_fds.end() && it->second.dir)
                {
                    if (whence != 0 || off < 0)
                    {
                        t_errno = 22;
                        return -1;
                    }
                    it->second.next = size_t(off);  // rewinddir / seekdir to a d_off
                    return off;
                }
                if (it != g_fds.end() && it->second.sock != INVALID_SOCKET)
                {
                    t_errno = 29;  // ESPIPE
                    return -1;
                }
            }
            int crt;
            SOCKET s;
            bool dir;
            if (!LookupFd(fd, crt, s, dir))
                return -1;
            int64_t r = _lseeki64(crt, off, whence);
            if (r < 0)
                SetErrnoFromCrt();
            return r;
        }

        // struct linux_dirent64 { u64 d_ino; s64 d_off; u16 d_reclen; u8 d_type; char d_name[]; }
        // Windows has no inode numbers: d_ino is the entry's position (never 0,
        // which readdir treats as a deleted entry); d_off is the next position.
        int64_t Getdents64(int32_t fd, uint8_t* buf, uint64_t count)
        {
            std::lock_guard<std::mutex> g(g_fdLock);
            auto it = g_fds.find(fd);
            if (it == g_fds.end())
            {
                t_errno = 9;
                return -1;
            }
            GuestFd& f = it->second;
            if (!f.dir)
            {
                t_errno = 20;
                return -1;
            }
            uint64_t used = 0;
            while (f.next < f.entries.size())
            {
                const auto& e = f.entries[f.next];
                uint64_t reclen = (19 + e.first.size() + 1 + 7) & ~uint64_t(7);
                if (used + reclen > count)
                {
                    if (used == 0)
                    {
                        t_errno = 22;
                        return -1;
                    }
                    break;
                }
                uint8_t* r = buf + used;
                memset(r, 0, size_t(reclen));
                uint64_t ino = f.next + 1;
                int64_t off = int64_t(f.next + 1);
                uint16_t rl = uint16_t(reclen);
                memcpy(r, &ino, 8);
                memcpy(r + 8, &off, 8);
                memcpy(r + 16, &rl, 2);
                r[18] = e.second ? 4 : 8;  // DT_DIR / DT_REG
                memcpy(r + 19, e.first.c_str(), e.first.size() + 1);
                used += reclen;
                f.next++;
            }
            return int64_t(used);
        }

        // ---- sockets (Winsock; Linux numbering of families, levels and options) ----
        void EnsureWinsock()
        {
            static std::once_flag once;
            std::call_once(once, [] {
                WSADATA d;
                WSAStartup(MAKEWORD(2, 2), &d);
            });
        }

        int HostFamily(int f) { return f == 10 ? AF_INET6 : f; }       // AF_INET6: 10 on Linux
        int GuestFamily(int f) { return f == AF_INET6 ? 10 : f; }

        int32_t Socket(int32_t domain, int32_t type, int32_t protocol)
        {
            EnsureWinsock();
            bool nonblock = (type & 04000) != 0;  // SOCK_NONBLOCK
            SOCKET s = socket(HostFamily(domain), type & 0xf, protocol);
            if (s == INVALID_SOCKET)
            {
                t_errno = SocketErrno(WSAGetLastError());
                PosixLog("socket", nullptr, -1);
                return -1;
            }
            if (nonblock)
            {
                u_long on = 1;
                if (ioctlsocket(s, FIONBIO, &on) == SOCKET_ERROR)
                {
                    t_errno = SocketErrno(WSAGetLastError());
                    closesocket(s);
                    PosixLog("socket (nonblocking)", nullptr, -1);
                    return -1;
                }
            }
            GuestFd f;
            f.sock = s;
            int32_t r = NewFd(std::move(f));
            PosixLog("socket", nullptr, r);
            return r;
        }

        std::vector<uint8_t> HostSockaddr(const uint8_t* addr, uint32_t len)
        {
            std::vector<uint8_t> v(addr, addr + len);
            if (len >= 2)
            {
                uint16_t fam;
                memcpy(&fam, addr, 2);
                fam = uint16_t(HostFamily(fam));
                memcpy(v.data(), &fam, 2);
            }
            return v;
        }

        std::string SockaddrText(const uint8_t* addr, uint32_t len)
        {
            char host[64] = "?";
            uint16_t fam = 0, port = 0;
            if (len >= 4)
            {
                memcpy(&fam, addr, 2);
                memcpy(&port, addr + 2, 2);
                port = ntohs(port);
            }
            if (fam == 2 && len >= 8)
                inet_ntop(AF_INET, addr + 4, host, sizeof host);
            else if (fam == 10 && len >= 24)
                inet_ntop(AF_INET6, addr + 8, host, sizeof host);
            return std::string(host) + ":" + std::to_string(port);
        }

        int32_t Connect(int32_t fd, const uint8_t* addr, uint32_t len)
        {
            int crt;
            SOCKET s;
            bool dir;
            if (!LookupFd(fd, crt, s, dir))
                return -1;
            if (s == INVALID_SOCKET)
            {
                t_errno = 88;  // ENOTSOCK
                return -1;
            }
            if (!addr || len < sizeof(uint16_t) || len > sizeof(sockaddr_storage))
            {
                t_errno = addr ? 22 : 14;
                return -1;
            }
            std::vector<uint8_t> h = HostSockaddr(addr, len);
            int32_t r = 0;
            if (connect(s, reinterpret_cast<const sockaddr*>(h.data()), int(h.size())) == SOCKET_ERROR)
            {
                int e = WSAGetLastError();
                t_errno = e == WSAEWOULDBLOCK ? 115 : SocketErrno(e);  // non-blocking connect: EINPROGRESS
                r = -1;
            }
            PosixLog("connect", SockaddrText(addr, len).c_str(), r);
            return r;
        }

        int32_t Setsockopt(int32_t fd, int32_t level, int32_t name, const void* value, uint32_t len)
        {
            int crt;
            SOCKET s;
            bool dir;
            if (!LookupFd(fd, crt, s, dir))
                return -1;
            if (s == INVALID_SOCKET)
            {
                t_errno = 88;
                return -1;
            }
            int hostLevel = level, hostName = -1;
            DWORD ms = 0;
            linger hostLinger{};
            const char* v = static_cast<const char*>(value);
            int vlen = int(len);
            if (level == 1)  // SOL_SOCKET
            {
                hostLevel = SOL_SOCKET;
                switch (name)
                {
                case 2: hostName = SO_REUSEADDR; break;
                case 6: hostName = SO_BROADCAST; break;
                case 7: hostName = SO_SNDBUF; break;
                case 8: hostName = SO_RCVBUF; break;
                case 9: hostName = SO_KEEPALIVE; break;
                case 13:  // SO_LINGER: Android uses two ints, Winsock uses two ushorts.
                {
                    int32_t guestLinger[2];
                    if (len < sizeof guestLinger)
                    {
                        t_errno = 22;
                        return -1;
                    }
                    if (!value)
                    {
                        t_errno = 14;
                        return -1;
                    }
                    memcpy(guestLinger, value, sizeof guestLinger);
                    if (guestLinger[0] && (guestLinger[1] < 0 || guestLinger[1] > USHRT_MAX))
                    {
                        t_errno = 22;
                        return -1;
                    }
                    hostName = SO_LINGER;
                    hostLinger.l_onoff = guestLinger[0] != 0;
                    hostLinger.l_linger = hostLinger.l_onoff ? static_cast<u_short>(guestLinger[1]) : 0;
                    v = reinterpret_cast<const char*>(&hostLinger);
                    vlen = sizeof hostLinger;
                    break;
                }
                case 20: case 21:  // SO_RCVTIMEO / SO_SNDTIMEO: struct timeval -> milliseconds
                {
                    hostName = name == 20 ? SO_RCVTIMEO : SO_SNDTIMEO;
                    int64_t tv[2];
                    if (len < sizeof tv)
                    {
                        t_errno = 22;
                        return -1;
                    }
                    if (!value)
                    {
                        t_errno = 14;
                        return -1;
                    }
                    memcpy(tv, value, sizeof tv);
                    if (tv[0] < 0 || tv[1] < 0 || tv[1] >= 1000000)
                    {
                        t_errno = 22;
                        return -1;
                    }
                    // Winsock uses zero to disable the timeout. Round positive
                    // fractions up and reject values that cannot fit a DWORD.
                    const DWORD fractionalMs = DWORD((tv[1] + 999) / 1000);
                    if (tv[0] > (MAXDWORD - fractionalMs) / 1000)
                    {
                        t_errno = 22;
                        return -1;
                    }
                    ms = DWORD(tv[0] * 1000 + fractionalMs);
                    v = reinterpret_cast<const char*>(&ms);
                    vlen = sizeof ms;
                    break;
                }
                }
            }
            else if (level == 6 && name == 1)  // IPPROTO_TCP, TCP_NODELAY
                hostName = TCP_NODELAY;
            if (hostName < 0)
            {
                t_errno = 92;  // ENOPROTOOPT: an option this layer does not map
                PosixLog("setsockopt (option not mapped)", (std::to_string(level) + "/" + std::to_string(name)).c_str(), -1);
                return -1;
            }
            if (setsockopt(s, hostLevel, hostName, v, vlen) == SOCKET_ERROR)
            {
                t_errno = SocketErrno(WSAGetLastError());
                return -1;
            }
            return 0;
        }

        // bionic struct addrinfo (BSD order): flags, family, socktype, protocol,
        // addrlen (u32), canonname, addr, next -- 48 bytes on arm64
        struct GuestAddrinfo
        {
            int32_t flags, family, socktype, protocol;
            uint32_t addrlen, pad;
            char* canonname;
            uint8_t* addr;
            GuestAddrinfo* next;
        };
        static_assert(sizeof(GuestAddrinfo) == 48, "bionic arm64 addrinfo");

        void Freeaddrinfo(GuestAddrinfo* a);

        int32_t Getaddrinfo(const char* node, const char* service, const GuestAddrinfo* hints, GuestAddrinfo** res)
        {
            if (!res)
                return 4;  // EAI_FAIL
            *res = nullptr;
            EnsureWinsock();
            addrinfo h{}, *list = nullptr;
            if (hints)
            {
                h.ai_flags = hints->flags & 7;  // AI_PASSIVE, AI_CANONNAME, AI_NUMERICHOST
                h.ai_family = HostFamily(hints->family);
                h.ai_socktype = hints->socktype;
                h.ai_protocol = hints->protocol;
            }
            int e = getaddrinfo(node, service, hints ? &h : nullptr, &list);
            if (e != 0)
            {
                int r;
                switch (e)
                {
                case WSATRY_AGAIN: r = 2; break;        // EAI_AGAIN
                case WSAHOST_NOT_FOUND: r = 8; break;   // EAI_NONAME
                case WSATYPE_NOT_FOUND: r = 9; break;   // EAI_SERVICE
                case WSAEAFNOSUPPORT: r = 5; break;     // EAI_FAMILY
                case WSA_NOT_ENOUGH_MEMORY: r = 6; break;
                default: r = 4;                         // EAI_FAIL
                }
                PosixLog("getaddrinfo", node, -r);
                return r;
            }
            GuestAddrinfo* first = nullptr;
            GuestAddrinfo** tail = &first;
            for (addrinfo* a = list; a; a = a->ai_next)
            {
                size_t canon = a->ai_canonname ? strlen(a->ai_canonname) + 1 : 0;
                auto* g = static_cast<GuestAddrinfo*>(calloc(1, sizeof(GuestAddrinfo) + a->ai_addrlen + canon));
                if (!g)
                {
                    Freeaddrinfo(first);
                    freeaddrinfo(list);
                    return 6;  // EAI_MEMORY
                }
                g->flags = a->ai_flags;
                g->family = GuestFamily(a->ai_family);
                g->socktype = a->ai_socktype;
                g->protocol = a->ai_protocol;
                g->addrlen = uint32_t(a->ai_addrlen);
                g->addr = reinterpret_cast<uint8_t*>(g + 1);
                memcpy(g->addr, a->ai_addr, a->ai_addrlen);
                uint16_t fam = uint16_t(GuestFamily(a->ai_addr->sa_family));
                memcpy(g->addr, &fam, 2);
                if (canon)
                {
                    g->canonname = reinterpret_cast<char*>(g->addr + a->ai_addrlen);
                    memcpy(g->canonname, a->ai_canonname, canon);
                }
                *tail = g;
                tail = &g->next;
            }
            freeaddrinfo(list);
            *res = first;
            PosixLog("getaddrinfo", node, 0);
            return 0;
        }

        void Freeaddrinfo(GuestAddrinfo* a)
        {
            while (a)
            {
                GuestAddrinfo* n = a->next;
                free(a);
                a = n;
            }
        }

        // ---- threads -------------------------------------------------------------------
        // pthread_t is a long on bionic: an id of this layer. Threads run detached
        // on the host; the start routine runs translated on the thread's own guest stack.
        std::atomic<uint64_t> g_threadIds{ 1 };

        // pthread_join / pthread_detach: a record per thread created here; the
        // host thread itself always runs detached
        struct ThreadRec
        {
            std::mutex m;
            std::condition_variable cv;
            bool done = false, detached = false;
            uint64_t result = 0;
        };
        std::mutex g_threadsLock;
        std::unordered_map<uint64_t, std::shared_ptr<ThreadRec>> g_threads;
        thread_local uint64_t t_threadId = 0;

        // __cxa_thread_atexit_impl: destructors of thread_local objects
        struct ThreadDtor
        {
            uint64_t fn, obj;
        };
        struct ThreadDtors
        {
            std::vector<ThreadDtor> list;
            void Run()
            {
                while (!list.empty())
                {
                    ThreadDtor d = list.back();
                    list.pop_back();
                    Ctx c{};
                    c.x[0] = d.obj;
                    RunGuestAt(d.fn - g_imageBase, c);
                }
            }
            ~ThreadDtors() { Run(); }
        };
        thread_local ThreadDtors t_dtors;

        int32_t CxaThreadAtexit(uint64_t fn, uint64_t obj, uint64_t)
        {
            if (!GuestRunnable(fn - g_imageBase))
                NativeFatal("__cxa_thread_atexit_impl: destrutor 0x%llx não traduzido",
                            static_cast<unsigned long long>(fn - g_imageBase));
            t_dtors.list.push_back({ fn, obj });
            return 0;
        }

        int32_t PthreadCreate(uint64_t* thread, const void* attr, uint64_t start, uint64_t arg)
        {
            uint64_t guest = start - g_imageBase;
            if (!GuestRunnable(guest))
                NativeFatal("pthread_create: start routine 0x%llx is not translated", static_cast<unsigned long long>(guest));
            uint64_t id = g_threadIds++;
            auto rec = std::make_shared<ThreadRec>();
            // pthread_attr_t (bionic): flags at offset 0, bit 0 = PTHREAD_CREATE_DETACHED
            rec->detached = attr && (*static_cast<const uint32_t*>(attr) & 1);
            {
                std::lock_guard<std::mutex> g(g_threadsLock);
                g_threads[id] = rec;
            }
            try
            {
                std::thread([guest, arg, id, rec] {
                    t_threadId = id;
                    Ctx c{};
                    c.x[0] = arg;
                    RunGuestAt(guest, c);
                    t_dtors.Run();
                    std::lock_guard<std::mutex> g(rec->m);
                    rec->result = c.x[0];
                    rec->done = true;
                    rec->cv.notify_all();
                    if (rec->detached)
                    {
                        std::lock_guard<std::mutex> g2(g_threadsLock);
                        g_threads.erase(id);
                    }
                }).detach();
            }
            catch (...)
            {
                std::lock_guard<std::mutex> g(g_threadsLock);
                g_threads.erase(id);
                return 11;  // EAGAIN
            }
            if (thread)
                *thread = id;
            NativeLog("posix: pthread_create start=0x%llx -> thread %llu", static_cast<unsigned long long>(guest),
                      static_cast<unsigned long long>(id));
            return 0;
        }

        int32_t PthreadJoin(uint64_t id, uint64_t* result)
        {
            std::shared_ptr<ThreadRec> rec;
            {
                std::lock_guard<std::mutex> g(g_threadsLock);
                auto it = g_threads.find(id);
                if (it == g_threads.end())
                    return 3;  // ESRCH
                rec = it->second;
            }
            if (rec->detached)
                return 22;  // EINVAL
            if (id == t_threadId)
                return 35;  // EDEADLK
            std::unique_lock<std::mutex> l(rec->m);
            rec->cv.wait(l, [&] { return rec->done; });
            if (result)
                *result = rec->result;
            std::lock_guard<std::mutex> g(g_threadsLock);
            g_threads.erase(id);
            return 0;
        }

        uint64_t PthreadSelf()
        {
            if (!t_threadId)
                t_threadId = g_threadIds++;  // a host thread that entered the module
            return t_threadId;
        }
        int32_t PthreadEqual(uint64_t a, uint64_t b) { return a == b; }
        int32_t AttrInit(uint32_t* a) { memset(a, 0, 56); return 0; }
        int32_t AttrDestroy(uint32_t*) { return 0; }
        int32_t AttrSetDetach(uint32_t* a, int32_t v) { *a = (*a & ~1u) | (v ? 1u : 0u); return 0; }
        int32_t AttrSetStack(uint32_t*, uint64_t) { return 0; }  // host threads use the host default stack
        int32_t Gettid() { return int32_t(GetCurrentThreadId()); }
        int32_t SchedYield() { SwitchToThread(); return 0; }

        struct GuestTimespec
        {
            int64_t sec, nsec;
        };

        int32_t Nanosleep(const GuestTimespec* req, GuestTimespec* rem)
        {
            if (!req || req->nsec < 0 || req->nsec >= 1000000000)
                return t_errno = 22, -1;
            std::this_thread::sleep_for(std::chrono::seconds(req->sec) + std::chrono::nanoseconds(req->nsec));
            if (rem)
                *rem = {};
            return 0;
        }

        // pthread_cond_t (48 bytes): a lazily created condition variable in the first word
        std::condition_variable_any* CondOf(void* cv)
        {
            auto* slot = reinterpret_cast<std::atomic<std::condition_variable_any*>*>(cv);
            auto* r = slot->load(std::memory_order_acquire);
            if (r)
                return r;
            std::lock_guard<std::mutex> g(g_mutexCreate);
            r = slot->load(std::memory_order_acquire);
            if (!r)
            {
                r = new std::condition_variable_any;
                slot->store(r, std::memory_order_release);
            }
            return r;
        }
        int32_t CondInit(void* cv, const void*) { memset(cv, 0, 48); return 0; }
        int32_t CondDestroy(void* cv)
        {
            delete reinterpret_cast<std::atomic<std::condition_variable_any*>*>(cv)->exchange(nullptr);
            return 0;
        }
        int32_t CondSignal(void* cv) { CondOf(cv)->notify_one(); return 0; }
        int32_t CondBroadcast(void* cv) { CondOf(cv)->notify_all(); return 0; }
        int32_t CondWait(void* cv, void* m) { CondOf(cv)->wait(*MutexOf(m)); return 0; }
        int32_t CondTimedwait(void* cv, void* m, const GuestTimespec* abs)
        {
            // CLOCK_REALTIME absolute time
            auto when = std::chrono::system_clock::time_point(std::chrono::duration_cast<std::chrono::system_clock::duration>(
                std::chrono::seconds(abs->sec) + std::chrono::nanoseconds(abs->nsec)));
            return CondOf(cv)->wait_until(*MutexOf(m), when) == std::cv_status::timeout ? 110 : 0;  // ETIMEDOUT
        }

        // ---- directories (bionic struct dirent: ino, off, reclen, type, name[256]) ----
        struct GuestDirent
        {
            uint64_t ino;
            int64_t off;
            uint16_t reclen;
            uint8_t type;
            char name[256];
        };
        struct GuestDir
        {
            HANDLE h = INVALID_HANDLE_VALUE;
            WIN32_FIND_DATAW fd{};
            bool first = true;
            int64_t index = 0;
            GuestDirent ent{};
        };

        GuestDir* Opendir(const char* path)
        {
            std::wstring p = HostPathOf(path);
            if (!p.empty() && p.back() != L'\\' && p.back() != L'/')
                p.push_back(L'\\');
            auto* d = new GuestDir;
            d->h = FindFirstFileW((p + L"*").c_str(), &d->fd);
            if (d->h == INVALID_HANDLE_VALUE)
            {
                t_errno = GetLastError() == ERROR_DIRECTORY ? 20 : 2;  // ENOTDIR / ENOENT
                delete d;
                return nullptr;
            }
            return d;
        }

        GuestDirent* Readdir(GuestDir* d)
        {
            if (!d)
                return nullptr;
            if (!d->first && !FindNextFileW(d->h, &d->fd))
                return nullptr;
            d->first = false;
            memset(&d->ent, 0, sizeof d->ent);
            WideCharToMultiByte(CP_UTF8, 0, d->fd.cFileName, -1, d->ent.name, sizeof d->ent.name, nullptr, nullptr);
            d->ent.type = (d->fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 4 : 8;  // DT_DIR : DT_REG
            d->ent.ino = uint64_t(++d->index);
            d->ent.off = d->index;
            d->ent.reclen = sizeof(GuestDirent);
            return &d->ent;
        }

        int32_t Closedir(GuestDir* d)
        {
            if (!d)
                return -1;
            FindClose(d->h);
            delete d;
            return 0;
        }

        int32_t Unlink(const char* path)
        {
            if (_wunlink(HostPathOf(path).c_str()) != 0)
            {
                SetErrnoFromCrt();
                return -1;
            }
            return 0;
        }

        int32_t Rmdir(const char* path)
        {
            if (_wrmdir(HostPathOf(path).c_str()) != 0)
            {
                SetErrnoFromCrt();
                return -1;
            }
            return 0;
        }

        int32_t PthreadDetach(uint64_t id)
        {
            std::lock_guard<std::mutex> g(g_threadsLock);
            auto it = g_threads.find(id);
            if (it == g_threads.end())
                return 0;  // finished detached, or a host thread
            std::lock_guard<std::mutex> g2(it->second->m);
            it->second->detached = true;
            if (it->second->done)
                g_threads.erase(it);
            return 0;
        }

        // ---- signals: Windows never delivers Linux signals ------------------------------
        // The handlers and masks are kept as the guest sets them; no signal arrives.
        std::mutex g_sigLock;
        uint64_t g_sigHandlers[65];
        thread_local uint64_t t_sigMask;

        uint64_t Signal(int32_t sig, uint64_t handler)
        {
            if (sig < 1 || sig > 64)
            {
                t_errno = 22;
                return ~uint64_t(0);  // SIG_ERR
            }
            std::lock_guard<std::mutex> g(g_sigLock);
            uint64_t old = g_sigHandlers[sig];
            g_sigHandlers[sig] = handler;
            return old;
        }

        int32_t Sigemptyset(uint64_t* set)
        {
            *set = 0;
            return 0;
        }

        int32_t Sigaddset(uint64_t* set, int32_t sig)
        {
            if (sig < 1 || sig > 64)
            {
                t_errno = 22;
                return -1;
            }
            *set |= uint64_t(1) << (sig - 1);
            return 0;
        }

        int32_t Sigprocmask(int32_t how, const uint64_t* set, uint64_t* old)
        {
            if (old)
                *old = t_sigMask;
            if (set)
            {
                if (how == 0) t_sigMask |= *set;        // SIG_BLOCK
                else if (how == 1) t_sigMask &= ~*set;  // SIG_UNBLOCK
                else if (how == 2) t_sigMask = *set;    // SIG_SETMASK
                else
                {
                    t_errno = 22;
                    return -1;
                }
            }
            return 0;
        }

        // ---- memory mappings -------------------------------------------------------------
        uint64_t Mmap(uint64_t addr, uint64_t len, int32_t prot, int32_t flags, int32_t fd, int64_t off)
        {
            const uint64_t failed = ~uint64_t(0);  // MAP_FAILED
            if (!len || (flags & 0x10))  // MAP_FIXED: the host cannot promise an address
            {
                t_errno = len ? 12 : 22;
                PosixLog("mmap (MAP_FIXED or empty)", nullptr, -1);
                return failed;
            }
            if (prot & 4)
                NativeLog("posix: mmap PROT_EXEC of %llu bytes: code made at run time cannot run translated",
                          static_cast<unsigned long long>(len));
            void* p = VirtualAlloc(nullptr, size_t(len), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!p)
            {
                t_errno = 12;
                return failed;
            }
            if (!(flags & 0x20))  // a file mapping: its contents from off (private copy)
            {
                int crt;
                SOCKET s;
                bool dir;
                if (!LookupFd(fd, crt, s, dir) || s != INVALID_SOCKET || dir)
                {
                    VirtualFree(p, 0, MEM_RELEASE);
                    t_errno = 19;  // ENODEV
                    return failed;
                }
                if ((flags & 1) && (prot & 2))
                    NativeLog("posix: MAP_SHARED writable mapping: changes are not written back to the file");
                HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(crt));
                OVERLAPPED ov{};
                ov.Offset = DWORD(uint64_t(off));
                ov.OffsetHigh = DWORD(uint64_t(off) >> 32);
                DWORD got = 0;
                if (!ReadFile(h, p, DWORD(len > 0xffffffffull ? 0xffffffffull : len), &got, &ov) &&
                    GetLastError() != ERROR_HANDLE_EOF)
                {
                    VirtualFree(p, 0, MEM_RELEASE);
                    t_errno = 5;
                    return failed;
                }
            }
            DWORD old;
            if (prot == 0)
                VirtualProtect(p, size_t(len), PAGE_NOACCESS, &old);
            else if (!(prot & 2))
                VirtualProtect(p, size_t(len), PAGE_READONLY, &old);
            PosixLog(flags & 0x20 ? "mmap anonymous" : "mmap file", nullptr, int64_t(len));
            return reinterpret_cast<uint64_t>(p);
        }

        // ---- process information -------------------------------------------------------
        // Android system properties do not exist on Windows: every property is unset,
        // which bionic reports as an empty value of length 0.
        int32_t SystemPropertyGet(const char* name, char* value)
        {
            if (value)
                value[0] = 0;
            PosixLog("__system_property_get (unset on Windows)", name, 0);
            return 0;
        }

        uint8_t g_atRandom[16];
        uint64_t Getauxval(uint64_t type)
        {
            switch (type)
            {
            case 6: return 4096;  // AT_PAGESZ
            case 16: return 3;    // AT_HWCAP: FP | ASIMD, what the translation implements
            case 26: return 0;    // AT_HWCAP2: none
            case 25:              // AT_RANDOM: 16 random bytes
            {
                static std::once_flag once;
                std::call_once(once, [] { BCryptGenRandom(nullptr, g_atRandom, sizeof g_atRandom, BCRYPT_USE_SYSTEM_PREFERRED_RNG); });
                return reinterpret_cast<uint64_t>(g_atRandom);
            }
            default:
                t_errno = 2;  // ENOENT: not in this process's auxiliary vector
                PosixLog("getauxval (absent)", std::to_string(type).c_str(), 0);
                return 0;
            }
        }

        // the loaded modules the guest can see: this module's own ELF image
        int32_t DlIteratePhdr(uint64_t callback, uint64_t data)
        {
            const uint8_t* base = reinterpret_cast<const uint8_t*>(g_imageBase);
            if (!base || memcmp(base, "\x7f" "ELF", 4) != 0)
                NativeFatal("dl_iterate_phdr: the image has no ELF header at its base");
            uint64_t phoff;
            uint16_t phnum;
            memcpy(&phoff, base + 0x20, 8);
            memcpy(&phnum, base + 0x38, 2);
            static std::string name = Utf8(NativeImagePath());
            struct
            {
                uint64_t addr, name, phdr;
                uint16_t phnum, pad[3];
                uint64_t adds, subs, tlsModid, tlsData;
            } info{ g_imageBase, reinterpret_cast<uint64_t>(name.c_str()), g_imageBase + phoff, phnum, {}, 1, 0, 0, 0 };
            static_assert(sizeof info == 64, "bionic dl_phdr_info");
            uint64_t guest = callback - g_imageBase;
            if (!GuestRunnable(guest))
                NativeFatal("dl_iterate_phdr: callback 0x%llx is not translated", static_cast<unsigned long long>(guest));
            Ctx c{};
            c.x[0] = reinterpret_cast<uint64_t>(&info);
            c.x[1] = sizeof info;
            c.x[2] = data;
            RunGuestAt(guest, c);
            return int32_t(c.x[0]);
        }

        void* Dlopen(const char* name, int32_t)
        {
            // no other ARM64 library is loaded in this process: the lookup fails as
            // it does on Android for a library that is not there
            t_errno = 2;
            PosixLog("dlopen (not available)", name, 0);
            return nullptr;
        }

        void* Dlsym(void*, const char* name)
        {
            PosixLog("dlsym (no library)", name, 0);
            return nullptr;
        }

        // clock(): process CPU time, CLOCKS_PER_SEC = 1000000 on Linux
        int64_t Clock()
        {
            FILETIME c, e, k, u;
            if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
                return -1;
            uint64_t t = (uint64_t(k.dwHighDateTime) << 32 | k.dwLowDateTime) + (uint64_t(u.dwHighDateTime) << 32 | u.dwLowDateTime);
            return int64_t(t / 10);
        }

        int32_t Rand()  // RAND_MAX is 0x7fffffff on bionic
        {
            unsigned v = 0;
            rand_s(&v);
            return int32_t(v & 0x7fffffff);
        }

        int32_t Atoi(const char* s) { return atoi(s); }
        int32_t Usleep(uint32_t us) { Sleep((us + 999) / 1000); return 0; }
        uint32_t SleepSeconds(uint32_t s) { Sleep(s * 1000); return 0; }

        int32_t Setpriority(int32_t which, int32_t who, int32_t prio)
        {
            if (which != 0 || who != 0)  // only PRIO_PROCESS of the calling thread maps to the host
            {
                t_errno = 1;  // EPERM
                return -1;
            }
            int p = prio < 0 ? THREAD_PRIORITY_ABOVE_NORMAL : prio > 0 ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL;
            if (!SetThreadPriority(GetCurrentThread(), p))
            {
                t_errno = 13;
                return -1;
            }
            return 0;
        }

        // __cxa_finalize(dso): runs the destructors registered for dso (all when null), last first
        void CxaFinalize(uint64_t dso)
        {
            std::vector<AtExit> run;
            {
                std::lock_guard<std::mutex> g(g_atExitLock);
                for (size_t i = g_atExit.size(); i-- > 0;)
                    if (!dso || g_atExit[i].dso == dso)
                    {
                        run.push_back(g_atExit[i]);
                        g_atExit.erase(g_atExit.begin() + ptrdiff_t(i));
                    }
            }
            for (const AtExit& a : run)
            {
                uint64_t guest = a.fn - g_imageBase;
                Ctx c{};
                c.x[0] = a.arg;
                RunGuestAt(guest, c);
            }
        }

        // sscanf: bionic's long is 64 bits, MSVC's 32: "%ld" becomes "%lld"; every
        // conversion stores through a pointer, passed on as it is
        void HSscanf(Ctx& c)
        {
            native::Enter(c);
            const char* str = reinterpret_cast<const char*>(c.x[0]);
            const char* fmt = reinterpret_cast<const char*>(c.x[1]);
            std::string f;
            for (const char* p = fmt; *p; ++p)
            {
                f += *p;
                if (*p != '%')
                    continue;
                if (p[1] == '%')
                {
                    f += *++p;
                    continue;
                }
                while (p[1] && strchr("*0123456789", p[1]))
                    f += *++p;
                if (p[1] == 'l' && p[2] != 'l' && p[2] && strchr("diuxXon", p[2]))
                {
                    f += "ll";
                    ++p;
                }
            }
            GuestArgs a = GuestArgs::FromRegisters(c, 2, 0);
            uint64_t v[16];
            for (auto& x : v)
                x = a.Int();
            int r = sscanf(str, f.c_str(), v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11],
                           v[12], v[13], v[14], v[15]);
            c.x[0] = uint64_t(int64_t(r));
        }

        int64_t Recv(int32_t fd, void* buf, uint64_t n, int32_t flags)
        {
            int crt;
            SOCKET s;
            bool dir;
            if (!LookupFd(fd, crt, s, dir))
                return -1;
            if (s == INVALID_SOCKET)
            {
                t_errno = 88;
                return -1;
            }
            // MSG_PEEK (2), MSG_OOB (1), MSG_WAITALL (0x100 on Linux, 8 on Windows)
            int f = (flags & 3) | ((flags & 0x100) ? MSG_WAITALL : 0);
            int r = recv(s, static_cast<char*>(buf), int(n > 0x7fffffffull ? 0x7fffffffull : n), f);
            if (r == SOCKET_ERROR)
            {
                t_errno = SocketErrno(WSAGetLastError());
                return -1;
            }
            return r;
        }

        int64_t Send(int32_t fd, const void* buf, uint64_t n, int32_t flags)
        {
            int crt;
            SOCKET s;
            bool dir;
            if (!LookupFd(fd, crt, s, dir))
                return -1;
            if (s == INVALID_SOCKET)
            {
                t_errno = 88;
                return -1;
            }
            int r = send(s, static_cast<const char*>(buf), int(n > 0x7fffffffull ? 0x7fffffffull : n), flags & 1);
            if (r == SOCKET_ERROR)
            {
                t_errno = SocketErrno(WSAGetLastError());
                return -1;
            }
            return r;
        }

        int32_t ParseSocketAddress(int32_t af, const char* src, void* dst)
        {
            EnsureWinsock();
            int r = ::InetPtonA(HostFamily(af), src, dst);
            if (r < 0)
                t_errno = 97;  // EAFNOSUPPORT
            return r;
        }

        int32_t Access(const char* path, int32_t mode)
        {
            std::wstring host = HostPathOf(path);
            int r = _waccess(host.c_str(), mode & 2 ? 2 : 0);  // W_OK; X_OK has no meaning for host files
            if (r != 0)
                SetErrnoFromCrt();
            PosixLog("access", path, r);
            return r;
        }

        // clock_gettime: CLOCK_REALTIME (0), CLOCK_MONOTONIC (1) and its variants
        int32_t ClockGettime(int32_t clk, int64_t* ts)
        {
            if (clk == 0)
            {
                FILETIME ft;
                GetSystemTimePreciseAsFileTime(&ft);
                uint64_t t = (uint64_t(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) - 116444736000000000ull;
                ts[0] = int64_t(t / 10000000);
                ts[1] = int64_t(t % 10000000) * 100;
                return 0;
            }
            if (clk == 1 || clk == 4 || clk == 7)  // MONOTONIC, MONOTONIC_RAW, BOOTTIME
            {
                LARGE_INTEGER f, c;
                QueryPerformanceFrequency(&f);
                QueryPerformanceCounter(&c);
                ts[0] = c.QuadPart / f.QuadPart;
                ts[1] = int64_t((c.QuadPart % f.QuadPart) * 1000000000ll / f.QuadPart);
                return 0;
            }
            if (clk == 2)  // CLOCK_PROCESS_CPUTIME_ID
            {
                int64_t us = Clock();
                ts[0] = us / 1000000;
                ts[1] = (us % 1000000) * 1000;
                return 0;
            }
            t_errno = 22;
            return -1;
        }

        // syscall(number, ...): the same system calls as svc (GuestSyscall)
        int64_t DoSyscall(uint64_t nr, const uint64_t* a, bool& known);

        void HSyscall(Ctx& c)
        {
            native::Enter(c);
            uint64_t args[6] = { c.x[1], c.x[2], c.x[3], c.x[4], c.x[5], c.x[6] };
            bool known = true;
            int64_t r = DoSyscall(c.x[0], args, known);
            c.x[0] = uint64_t(r);
        }

        int64_t DoSyscall(uint64_t nr, const uint64_t* a, bool& known)
        {
            known = true;
            switch (nr)
            {
            case 56: return OpenAt(int32_t(a[0]), reinterpret_cast<const char*>(a[1]), int32_t(a[2]), uint32_t(a[3]));
            case 57: return Close(int32_t(a[0]));
            case 61: return Getdents64(int32_t(a[0]), reinterpret_cast<uint8_t*>(a[1]), a[2]);
            case 62: return Lseek(int32_t(a[0]), int64_t(a[1]), int32_t(a[2]));
            case 63: return Read(int32_t(a[0]), reinterpret_cast<void*>(a[1]), a[2]);
            case 64: return Write(int32_t(a[0]), reinterpret_cast<const void*>(a[1]), a[2]);
            case 113: return ClockGettime(int32_t(a[0]), reinterpret_cast<int64_t*>(a[1]));
            case 172: return int64_t(GetCurrentProcessId());  // getpid
            case 178: return int64_t(GetCurrentThreadId());   // gettid
            default:
                known = false;
                t_errno = 38;  // ENOSYS: not implemented on this host
                PosixLog("syscall not implemented", std::to_string(nr).c_str(), -1);
                return -1;
            }
        }

        // ---- qsort / bsearch ------------------------------------------------------------
        // The comparator is guest code: it runs translated, below the caller's guest frame
        // (SetGuestStackPointer), once per comparison. A host function pointer (e.g. a bound
        // libc function the guest passed) is called directly.
        struct GuestCmp
        {
            Function f;
            uint64_t host;
        };

        GuestCmp ResolveComparator(uint64_t fn, const char* who)
        {
            uint64_t guest = fn - g_imageBase;
            if (fn && guest < g_imageSize)
            {
                Function f = FindFunction(guest);
                if (!f && HybridCanRun(fn))
                    return { nullptr, HybridThunk(fn) };
                if (!f)
                    NativeFatal("%s: comparator 0x%llx is not translated", who, static_cast<unsigned long long>(guest));
                return { f, 0 };
            }
            if (!fn)
                NativeFatal("%s: null comparator", who);
            return { nullptr, fn };
        }

        int __cdecl GuestCompare(void* ctx, const void* a, const void* b)
        {
            auto* g = static_cast<GuestCmp*>(ctx);
            if (!g->f)
                return reinterpret_cast<int (*)(const void*, const void*)>(g->host)(a, b);
            Ctx c{};
            c.x[0] = reinterpret_cast<uint64_t>(a);
            c.x[1] = reinterpret_cast<uint64_t>(b);
            EnterGuest(g->f, c);
            return static_cast<int32_t>(c.x[0]);
        }

        void QsortRaw(Ctx& c)
        {
            SetGuestStackPointer(c.sp);
            GuestCmp g = ResolveComparator(c.x[3], "qsort");
            if (c.x[1] > 1 && c.x[2])
                qsort_s(reinterpret_cast<void*>(c.x[0]), c.x[1], c.x[2], GuestCompare, &g);
        }

        void BsearchRaw(Ctx& c)
        {
            SetGuestStackPointer(c.sp);
            GuestCmp g = ResolveComparator(c.x[4], "bsearch");
            c.x[0] = reinterpret_cast<uint64_t>(bsearch_s(reinterpret_cast<const void*>(c.x[0]),
                                                          reinterpret_cast<const void*>(c.x[1]), c.x[2], c.x[3],
                                                          GuestCompare, &g));
        }

        struct Entry
        {
            const char* name;
            Function handler;
        };

        const Entry kTable[] = {
            { "qsort", &QsortRaw }, { "bsearch", &BsearchRaw },
            { "__errno", N<&Errno> }, { "strerror", N<&Strerror> }, { "strerror_r", N<&StrerrorR> },
            { "abort", N<&Abort> }, { "exit", N<&Exit> }, { "__stack_chk_fail", N<&StackChkFail> },
            { "__assert2", N<&Assert2> }, { "__cxa_atexit", N<&CxaAtexit> }, { "getenv", N<&Getenv> },
            { "malloc", N<&Malloc> }, { "calloc", N<&Calloc> }, { "realloc", N<&Realloc> }, { "free", N<&Free> },
            { "posix_memalign", N<&PosixMemalign> }, { "memalign", N<&Memalign> }, { "aligned_alloc", N<&Memalign> },
            { "memcpy", N<&Memcpy> }, { "memmove", N<&Memmove> }, { "memset", N<&Memset> }, { "memcmp", N<&Memcmp> },
            { "memchr", N<&Memchr> }, { "strlen", N<&Strlen> }, { "strcmp", N<&Strcmp> }, { "strncmp", N<&Strncmp> },
            { "strncasecmp", N<&Strncasecmp> }, { "strcpy", N<&Strcpy> }, { "strncpy", N<&Strncpy> },
            { "strchr", N<&Strchr> }, { "strrchr", N<&Strrchr> }, { "strstr", N<&Strstr> },
            { "strtol", N<&Strtol> }, { "strtoul", N<&Strtoul> }, { "strtoull", N<&Strtoul> }, { "strtod", N<&Strtod> },
            { "strtof", N<&Strtof> },
            { "isprint", N<&Isprint> }, { "isdigit", N<&Isdigit> }, { "tolower", N<&Tolower> }, { "toupper", N<&Toupper> },
            { "wctob", N<&Wctob> }, { "btowc", N<&Btowc> }, { "wctype", N<&Wctype> },
            { "fopen", N<&Fopen> }, { "fclose", N<&Fclose> }, { "fread", N<&Fread> }, { "fwrite", N<&Fwrite> },
            { "fseek", N<&Fseek> }, { "fseeko", N<&Fseek> }, { "ftell", N<&Ftell> }, { "ftello", N<&Ftell> },
            { "fflush", N<&Fflush> }, { "feof", N<&Feof> }, { "ferror", N<&Ferror> }, { "fputs", N<&Fputs> },
            { "fputc", N<&Fputc> }, { "putc", N<&Fputc> }, { "fgets", N<&Fgets> },
            { "stat", N<&Stat> }, { "lstat", N<&Stat> }, { "mkdir", N<&Mkdir> }, { "remove", N<&Remove> },
            { "rename", N<&Rename> }, { "time", N<&Time> }, { "gettimeofday", N<&Gettimeofday> },
            { "pthread_mutex_init", N<&MutexInit> }, { "pthread_mutex_lock", N<&MutexLock> },
            { "pthread_mutex_trylock", N<&MutexTrylock> }, { "pthread_mutex_unlock", N<&MutexUnlock> },
            { "pthread_mutex_destroy", N<&MutexDestroy> }, { "pthread_once", N<&PthreadOnce> },
            { "pthread_key_create", N<&KeyCreate> }, { "pthread_key_delete", N<&KeyDelete> },
            { "pthread_getspecific", N<&GetSpecific> }, { "pthread_setspecific", N<&SetSpecific> },
            { "floor", N<&Floor> }, { "ceil", N<&Ceil> }, { "trunc", N<&Trunc> }, { "fmod", N<&Fmod> },
            { "pow", N<&Pow> }, { "sqrt", N<&Sqrt> }, { "exp", N<&Exp> }, { "log", N<&Log> }, { "log10", N<&Log10> },
            { "ldexp", N<&Ldexp> }, { "frexp", N<&Frexp> }, { "modf", N<&Modf> }, { "sin", N<&Sin> },
            { "cos", N<&Cos> }, { "tan", N<&Tan> },
            { "snprintf", HSnprintf }, { "sprintf", HSprintf }, { "fprintf", HFprintf }, { "printf", HPrintf },
            { "vsnprintf", N<&Vsnprintf> }, { "vsprintf", N<&Vsprintf> }, { "vfprintf", N<&Vfprintf> },
            { "setsockopt", N<&Setsockopt> },
            // POSIX descriptors, sockets, threads, signals, mappings, process information
            { "open", N<&Open> }, { "openat", N<&OpenAt> }, { "read", N<&Read> }, { "write", N<&Write> },
            { "close", N<&Close> }, { "lseek", N<&Lseek> }, { "socket", N<&Socket> }, { "connect", N<&Connect> },
            { "getaddrinfo", N<&Getaddrinfo> }, { "freeaddrinfo", N<&Freeaddrinfo> },
            { "pthread_create", N<&PthreadCreate> }, { "pthread_detach", N<&PthreadDetach> },
            { "pthread_join", N<&PthreadJoin> }, { "pthread_self", N<&PthreadSelf> }, { "pthread_equal", N<&PthreadEqual> },
            { "pthread_attr_init", N<&AttrInit> }, { "pthread_attr_destroy", N<&AttrDestroy> },
            { "pthread_attr_setdetachstate", N<&AttrSetDetach> }, { "pthread_attr_setstacksize", N<&AttrSetStack> },
            { "pthread_cond_init", N<&CondInit> }, { "pthread_cond_destroy", N<&CondDestroy> },
            { "pthread_cond_signal", N<&CondSignal> }, { "pthread_cond_broadcast", N<&CondBroadcast> },
            { "pthread_cond_wait", N<&CondWait> }, { "pthread_cond_timedwait", N<&CondTimedwait> },
            { "__cxa_thread_atexit_impl", N<&CxaThreadAtexit> }, { "gettid", N<&Gettid> },
            { "sched_yield", N<&SchedYield> }, { "nanosleep", N<&Nanosleep> },
            { "opendir", N<&Opendir> }, { "readdir", N<&Readdir> }, { "closedir", N<&Closedir> },
            { "unlink", N<&Unlink> }, { "rmdir", N<&Rmdir> },
            { "signal", N<&Signal> }, { "sigemptyset", N<&Sigemptyset> }, { "sigaddset", N<&Sigaddset> },
            { "sigprocmask", N<&Sigprocmask> }, { "mmap", N<&Mmap> },
            { "__system_property_get", N<&SystemPropertyGet> }, { "getauxval", N<&Getauxval> },
            { "dl_iterate_phdr", N<&DlIteratePhdr> }, { "dlopen", N<&Dlopen> }, { "dlsym", N<&Dlsym> },
            { "clock", N<&Clock> }, { "rand", N<&Rand> }, { "atoi", N<&Atoi> }, { "usleep", N<&Usleep> },
            { "sleep", N<&SleepSeconds> }, { "setpriority", N<&Setpriority> },
            { "__cxa_finalize", N<&CxaFinalize> }, { "sscanf", HSscanf }, { "syscall", HSyscall },
            { "recv", N<&Recv> }, { "send", N<&Send> }, { "inet_pton", N<&ParseSocketAddress> }, { "access", N<&Access> },
            { "clock_gettime", N<&ClockGettime> },
        };
    }

    // svc #0 of the translated code: x8 = number, x0..x5 = arguments; the kernel's
    // convention returns -errno in x0
    void GuestSyscall(Ctx& c, uint64_t pc)
    {
        uint64_t args[6] = { c.x[0], c.x[1], c.x[2], c.x[3], c.x[4], c.x[5] };
        bool known = true;
        int64_t r = DoSyscall(c.x[8], args, known);
        if (!known)
            NativeLog("posix: svc at 0x%llx: system call %llu is not implemented (ENOSYS)",
                      static_cast<unsigned long long>(pc), static_cast<unsigned long long>(c.x[8]));
        c.x[0] = uint64_t(r < 0 ? -int64_t(t_errno) : r);
    }

    Function LibcImport(const char* name)
    {
        static const std::unordered_map<std::string, Function> table = [] {
            std::unordered_map<std::string, Function> t;
            for (const Entry& e : kTable)
                t[e.name] = e.handler;
            return t;
        }();
        auto it = table.find(name);
        return it != table.end() ? it->second : nullptr;
    }

    uint64_t LibcData(const char* name)
    {
        if (strcmp(name, "__sF") == 0)
            return reinterpret_cast<uint64_t>(g_sF);
        if (strcmp(name, "_ctype_") == 0)
            return reinterpret_cast<uint64_t>(&g_ctype);
        return 0;
    }

    // ---- guest varargs (AAPCS64) ----------------------------------------------------

    GuestArgs GuestArgs::FromRegisters(const Ctx& c, int namedInt, int namedFp)
    {
        GuestArgs a{};
        a.c = &c;
        a.gr = namedInt;
        a.vr = namedFp;
        a.stack = c.sp;  // stack arguments start at the caller's sp
        return a;
    }

    GuestArgs GuestArgs::FromVaList(uint64_t va)
    {
        // struct va_list { void* __stack; void* __gr_top; void* __vr_top; int __gr_offs; int __vr_offs; }
        GuestArgs a{};
        a.list = true;
        a.vaStack = Load<uint64_t>(va);
        a.grTop = Load<uint64_t>(va + 8);
        a.vrTop = Load<uint64_t>(va + 16);
        a.grOffs = Load<int32_t>(va + 24);
        a.vrOffs = Load<int32_t>(va + 28);
        return a;
    }

    uint64_t GuestArgs::Int()
    {
        if (list)
        {
            if (grOffs < 0)
            {
                uint64_t v = Load<uint64_t>(grTop + int64_t(grOffs));
                grOffs += 8;
                return v;
            }
            uint64_t v = Load<uint64_t>(vaStack);
            vaStack += 8;
            return v;
        }
        if (gr < 8)
            return c->x[gr++];
        uint64_t v = Load<uint64_t>(stack);
        stack += 8;
        return v;
    }

    double GuestArgs::Double()
    {
        if (list)
        {
            if (vrOffs < 0)
            {
                double v = Load<double>(vrTop + int64_t(vrOffs));
                vrOffs += 16;
                return v;
            }
            double v = Load<double>(vaStack);
            vaStack += 8;
            return v;
        }
        if (vr < 8)
            return c->v[vr++].f64[0];
        double v = Load<double>(stack);
        stack += 8;
        return v;
    }

    int FormatGuest(char* out, size_t size, const char* fmt, GuestArgs& args, size_t* needed)
    {
        std::string s;
        if (!fmt)
            fmt = "(null)";
        for (const char* p = fmt; *p;)
        {
            if (*p != '%')
            {
                s += *p++;
                continue;
            }
            const char* start = p++;
            if (*p == '%')
            {
                s += '%';
                p++;
                continue;
            }
            std::string spec = "%";
            while (*p && strchr("-+ #0'", *p))
                spec += *p++;
            if (*p == '*')
            {
                spec += std::to_string(int32_t(args.Int()));
                p++;
            }
            else
                while (*p >= '0' && *p <= '9')
                    spec += *p++;
            if (*p == '.')
            {
                spec += *p++;
                if (*p == '*')
                {
                    spec += std::to_string(int32_t(args.Int()));
                    p++;
                }
                else
                    while (*p >= '0' && *p <= '9')
                        spec += *p++;
            }
            // length: bionic long / size_t / intmax_t / ptrdiff_t are 64 bits
            int len = 0;  // 0 int, 1 char, 2 short, 8 64-bit, 16 long double
            if (*p == 'h')
            {
                len = p[1] == 'h' ? (p += 2, 1) : (p += 1, 2);
            }
            else if (*p == 'l')
            {
                len = 8;
                p += p[1] == 'l' ? 2 : 1;
            }
            else if (*p == 'z' || *p == 'j' || *p == 't' || *p == 'q')
            {
                len = 8;
                p++;
            }
            else if (*p == 'L')
            {
                len = 16;
                p++;
            }
            char conv = *p ? *p++ : 0;
            char buf[512];
            switch (conv)
            {
            case 'd': case 'i':
            {
                int64_t v = int64_t(args.Int());
                if (len == 0) v = int32_t(v);
                else if (len == 1) v = int8_t(v);
                else if (len == 2) v = int16_t(v);
                snprintf(buf, sizeof buf, (spec + "lld").c_str(), static_cast<long long>(v));
                s += buf;
                break;
            }
            case 'u': case 'x': case 'X': case 'o':
            {
                uint64_t v = args.Int();
                if (len == 0) v = uint32_t(v);
                else if (len == 1) v = uint8_t(v);
                else if (len == 2) v = uint16_t(v);
                snprintf(buf, sizeof buf, (spec + "ll" + conv).c_str(), static_cast<unsigned long long>(v));
                s += buf;
                break;
            }
            case 'c':
                s += char(args.Int());
                break;
            case 's':
            {
                const char* v = reinterpret_cast<const char*>(args.Int());
                if (!v)
                    v = "(null)";
                if (spec == "%")
                    s += v;
                else
                {
                    int n = snprintf(nullptr, 0, (spec + "s").c_str(), v);
                    std::vector<char> b(size_t(n) + 1);
                    snprintf(b.data(), b.size(), (spec + "s").c_str(), v);
                    s += b.data();
                }
                break;
            }
            case 'p':
            {
                uint64_t v = args.Int();
                snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
                s += buf;
                break;
            }
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            {
                if (len == 16)
                    NativeFatal("printf %%L%c (128-bit long double) in \"%s\" is not supported", conv, fmt);
                double v = args.Double();
                int n = snprintf(nullptr, 0, (spec + conv).c_str(), v);
                std::vector<char> b(size_t(n) + 1);
                snprintf(b.data(), b.size(), (spec + conv).c_str(), v);
                s += b.data();
                break;
            }
            case 'n':
                NativeFatal("printf %%n in \"%s\" refused", fmt);
            default:
                s.append(start, p);  // unknown conversion: copied as is (bionic prints it)
                break;
            }
        }
        *needed = s.size();
        if (out && size)
        {
            size_t n = s.size() < size - 1 ? s.size() : size - 1;
            memcpy(out, s.data(), n);
            out[n] = 0;
        }
        return int(s.size());
    }

    size_t LuaFormatArgs(const char* fmt, GuestArgs& args, uint64_t* out, size_t max)
    {
        // the argument classes of lj_strfmt_pushvf (LuaJIT 2.1): flags,
        // width and precision are literal digits there (no '*')
        size_t n = 0;
        for (const char* p = fmt; p && *p; p++)
        {
            if (*p != '%')
                continue;
            p++;
            if (*p == '%')
                continue;
            while (*p && strchr("-+ #0123456789.", *p))
                p++;
            if (!*p)
                break;
            if (n >= max)
                NativeFatal("too many arguments for \"%s\"", fmt);
            switch (*p)
            {
            case 'd': case 'i': case 'c': case 'u': case 'x': case 'X': case 'o':
                out[n++] = uint32_t(args.Int());
                break;
            case 'a': case 'A': case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
            {
                double d = args.Double();
                memcpy(&out[n++], &d, 8);
                break;
            }
            case 's': case 'p': case 'q':
                out[n++] = args.Int();
                break;
            default:
                break;
            }
        }
        return n;
    }
}
