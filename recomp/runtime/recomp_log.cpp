#include "recomp_log.h"

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace recomp
{
    namespace
    {
        FILE* OpenLog()
        {
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&OpenLog), &self);
            wchar_t path[MAX_PATH * 4];
            DWORD len = GetModuleFileNameW(self, path, DWORD(MAX_PATH * 4));
            std::wstring p(path, len);
            std::wstring dir = p.substr(0, p.find_last_of(L"\\/") + 1);
            // everything the runtime writes to stderr (traps, fatal errors)
            // lands next to the log instead of being lost
            _wfreopen((dir + L"unityrecomp_stderr.log").c_str(), L"w", stderr);
            return _wfopen((dir + L"unityrecomp_recomp.log").c_str(), L"w");
        }
    }

    void Log(const char* format, ...)
    {
        static std::mutex lock;
        static FILE* file = OpenLog();
        char buf[2048];
        va_list ap;
        va_start(ap, format);
        vsnprintf(buf, sizeof buf, format, ap);
        va_end(ap);
        std::lock_guard<std::mutex> guard(lock);
        fprintf(stderr, "UnityRecomp: %s\n", buf);
        fflush(stderr);
        if (file)
        {
            fprintf(file, "%s\n", buf);
            fflush(file);
        }
    }
}
