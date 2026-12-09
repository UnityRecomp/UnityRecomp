// libc (bionic), pthread and libm functions a native module imports, bound by
// name to the host's equivalents. Values cross with bionic's conventions:
// errno numbers are Linux's, long is 64 bits, struct stat has the arm64
// layout, paths may be Android paths (mapped like recomp/jni/android_natives.cpp).
// A symbol not listed here stays unbound; calling it stops with its name.
#include "recomp_native_module.h"

#include <atomic>
#include <cerrno>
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
            Function f = guest < g_imageSize ? FindFunction(guest) : nullptr;
            if (!f)
                NativeFatal("pthread_once routine 0x%llx is not translated", static_cast<unsigned long long>(guest));
            EnterGuest(f, c);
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

        // sockets are not part of a native module's host layer: a socket
        // option on a descriptor the host never created fails like a bad fd
        int32_t Setsockopt(int32_t, int32_t, int32_t, const void*, uint32_t)
        {
            t_errno = 88;  // ENOTSOCK
            return -1;
        }

        struct Entry
        {
            const char* name;
            Function handler;
        };

        const Entry kTable[] = {
            { "__errno", N<&Errno> }, { "strerror", N<&Strerror> }, { "strerror_r", N<&StrerrorR> },
            { "abort", N<&Abort> }, { "exit", N<&Exit> }, { "__stack_chk_fail", N<&StackChkFail> },
            { "__assert2", N<&Assert2> }, { "__cxa_atexit", N<&CxaAtexit> }, { "getenv", N<&Getenv> },
            { "malloc", N<&Malloc> }, { "calloc", N<&Calloc> }, { "realloc", N<&Realloc> }, { "free", N<&Free> },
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
        };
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
