// Windows implementation of Unity's ClassLibraryPAL ("System.Native", the
// SystemNative_* functions) for Android builds of Unity 2021+ (UnityRecomp).
//
// The Android class libraries call this POSIX layer directly (it is linked into
// the game's libil2cpp.so); the native Windows libil2cpp does not have it. Same
// structures and semantics as os/ClassLibraryPAL/pal_io.cpp & co, implemented
// over the CRT and Win32: functions return -1 and leave a POSIX errno (also in
// the Win32 last error, which the P/Invoke wrappers store), and the managed side
// converts it with ConvertErrorPlatformToPal, as on Android.
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <sys/types.h>
#include <direct.h>
#include <io.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>

#include "elf_image.h"
#include "native_adapter.h"
#include "recomp_log.h"
#include "host_path.h"

namespace
{
#include "pal_errno_table.inc"

    int32_t Fail(int e)
    {
        errno = e;
        SetLastError(DWORD(e));
        return -1;
    }

    int32_t Done(int r)
    {
        if (r < 0)
            return Fail(errno);
        SetLastError(0);
        return r;
    }

    std::wstring Wide(const char* utf8)
    {
        if (!utf8)
            return std::wstring();
        utf8 = recomp::HostPath(utf8);  // Unix-combined Windows paths (host_path.h)
        int n =MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
        std::wstring w(n > 0 ? n - 1 : 0, L'\0');
        if (n > 1)
            MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &w[0], n);
        return w;
    }

    int ErrnoFromWin32(DWORD e)
    {
        switch (e)
        {
        case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: return ENOENT;
        case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: return EACCES;
        case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return EEXIST;
        case ERROR_DIR_NOT_EMPTY: return ENOTEMPTY;
        case ERROR_NOT_SAME_DEVICE: return EXDEV;
        case ERROR_PRIVILEGE_NOT_HELD: return EPERM;
        case ERROR_DISK_FULL: return ENOSPC;
        default: return EIO;
        }
    }

    // ---- types shared with the managed side (pal_mirror_structs.h) ----------
    struct FileStatus
    {
        int32_t Flags;
        int32_t Mode;
        uint32_t Uid;
        uint32_t Gid;
        int64_t Size;
        int64_t ATime, ATimeNsec, MTime, MTimeNsec, CTime, CTimeNsec, BirthTime, BirthTimeNsec;
        int64_t Dev;
        int64_t Ino;
        uint32_t UserFlags;
    };
    struct DirectoryEntry
    {
        char* Name;
        int32_t NameLength;
        int32_t InodeType;
    };
    enum { PAL_DT_DIR = 4, PAL_DT_REG = 8, FILESTATUS_FLAGS_HAS_BIRTHTIME = 1 };
    enum : int32_t { S_IFMT_ = 0xF000, S_IFDIR_ = 0x4000, S_IFREG_ = 0x8000 };
    constexpr uint32_t kUid = 1000, kGid = 1000;  // the files of this "user"

    int32_t Stat(const char* path, FileStatus* out)
    {
        struct _stat64 st;
        static const bool trace = getenv("DUR_TRACE_PAL") != nullptr;
        int r = _wstat64(Wide(path).c_str(), &st);
        if (trace)
            recomp::Log("PAL stat(\"%s\") -> %d", path ? path : "(null)", r == 0 ? 0 : errno);
        if (r != 0)
            return Fail(errno);
        memset(out, 0, sizeof *out);
        bool dir = (st.st_mode & _S_IFDIR) != 0;
        out->Mode = (dir ? S_IFDIR_ : S_IFREG_) | ((st.st_mode & _S_IWRITE) ? 0644 : 0444) | (dir ? 0111 : 0);
        out->Uid = kUid;
        out->Gid = kGid;
        out->Size = st.st_size;
        out->ATime = st.st_atime;
        out->MTime = st.st_mtime;
        out->CTime = st.st_ctime;
        out->BirthTime = st.st_ctime;  // Windows st_ctime is the creation time
        out->Flags = FILESTATUS_FLAGS_HAS_BIRTHTIME;
        out->Dev = st.st_dev;
        out->Ino = st.st_ino;
        SetLastError(0);
        return 0;
    }

    struct DirWrapper
    {
        HANDLE find = INVALID_HANDLE_VALUE;
        WIN32_FIND_DATAW data;
        bool first = true;
        std::vector<char*> names;
    };

    // ---- the API ----------------------------------------------------------------
    int32_t ConvertErrorPlatformToPal(int32_t e) { return PalFromErrno(e); }
    int32_t ConvertErrorPalToPlatform(int32_t p) { return ErrnoFromPal(p); }

    const char* StrErrorR(int32_t e, char* buffer, int32_t size)
    {
        if (!buffer || size <= 0)
            return nullptr;
        strerror_s(buffer, size_t(size), e);
        return buffer;
    }

    void GetNonCryptographicallySecureRandomBytes(uint8_t* buffer, int32_t length)
    {
        if (length > 0)
            BCryptGenRandom(nullptr, buffer, ULONG(length), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    }

    int32_t Stat2(const char* path, FileStatus* out) { return Stat(path, out); }
    int32_t LStat2(const char* path, FileStatus* out) { return Stat(path, out); }  // no symlinks followed differently

    int32_t FStat2(intptr_t handle, FileStatus* out)
    {
        BY_HANDLE_FILE_INFORMATION info;
        if (!GetFileInformationByHandle(reinterpret_cast<HANDLE>(handle), &info))
            return Fail(ErrnoFromWin32(GetLastError()));
        memset(out, 0, sizeof *out);
        bool dir = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        out->Mode = (dir ? S_IFDIR_ | 0755 : S_IFREG_ | 0644);
        out->Uid = kUid;
        out->Gid = kGid;
        out->Size = (int64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
        auto unix = [](FILETIME ft) { return int64_t(((uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10000000ull) - 11644473600ll; };
        out->ATime = unix(info.ftLastAccessTime);
        out->MTime = out->CTime = unix(info.ftLastWriteTime);
        out->BirthTime = unix(info.ftCreationTime);
        out->Flags = FILESTATUS_FLAGS_HAS_BIRTHTIME;
        out->Ino = (int64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
        SetLastError(0);
        return 0;
    }

    void* OpenDir(const char* path)
    {
        std::wstring pattern = Wide(path);
        if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/')
            pattern += L'\\';
        pattern += L'*';
        auto* d = new DirWrapper;
        d->find = FindFirstFileW(pattern.c_str(), &d->data);
        if (d->find == INVALID_HANDLE_VALUE)
        {
            int e = ErrnoFromWin32(GetLastError());
            delete d;
            Fail(e);
            return nullptr;
        }
        SetLastError(0);
        return d;
    }

    int32_t GetReadDirRBufferSize() { return 0; }

    // 0: an entry was read; -1: no more entries; otherwise an errno
    int32_t ReadDirR(void* dir, uint8_t*, int32_t, DirectoryEntry* out)
    {
        auto* d = static_cast<DirWrapper*>(dir);
        if (!d->first && !FindNextFileW(d->find, &d->data))
        {
            DWORD e = GetLastError();
            return e == ERROR_NO_MORE_FILES ? -1 : ErrnoFromWin32(e);
        }
        d->first = false;
        int n = WideCharToMultiByte(CP_UTF8, 0, d->data.cFileName, -1, nullptr, 0, nullptr, nullptr);
        char* name = static_cast<char*>(malloc(n > 0 ? n : 1));
        WideCharToMultiByte(CP_UTF8, 0, d->data.cFileName, -1, name, n, nullptr, nullptr);
        d->names.push_back(name);
        out->Name = name;
        out->NameLength = -1;
        out->InodeType = (d->data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? PAL_DT_DIR : PAL_DT_REG;
        return 0;
    }

    int32_t CloseDir(void* dir)
    {
        auto* d = static_cast<DirWrapper*>(dir);
        if (d->find != INVALID_HANDLE_VALUE)
            FindClose(d->find);
        for (char* n : d->names)
            free(n);
        delete d;
        return 0;
    }

    int32_t MkDir(const char* path, int32_t) { return Done(_wmkdir(Wide(path).c_str())); }
    int32_t ChMod(const char* path, int32_t mode) { return Done(_wchmod(Wide(path).c_str(), (mode & 0200) ? (_S_IREAD | _S_IWRITE) : _S_IREAD)); }
    int32_t RmDir(const char* path) { return Done(_wrmdir(Wide(path).c_str())); }
    int32_t Unlink(const char* path) { return Done(_wunlink(Wide(path).c_str())); }

    int32_t Rename(const char* from, const char* to)
    {
        // POSIX rename replaces an existing destination
        if (!MoveFileExW(Wide(from).c_str(), Wide(to).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
            return Fail(ErrnoFromWin32(GetLastError()));
        SetLastError(0);
        return 0;
    }

    int32_t Link(const char* source, const char* target)
    {
        if (!CreateHardLinkW(Wide(target).c_str(), Wide(source).c_str(), nullptr))
            return Fail(ErrnoFromWin32(GetLastError()));
        SetLastError(0);
        return 0;
    }

    int32_t Symlink(const char* target, const char* link)
    {
        if (!CreateSymbolicLinkW(Wide(link).c_str(), Wide(target).c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE))
            return Fail(ErrnoFromWin32(GetLastError()));
        SetLastError(0);
        return 0;
    }

    int32_t ReadLink(const char*, char*, int32_t) { return Fail(EINVAL); }  // not a link

    // source/destination are file handles of the native runtime (HANDLE on Windows)
    int32_t CopyFile(intptr_t source, intptr_t destination)
    {
        std::vector<char> buf(1 << 16);
        for (;;)
        {
            DWORD got = 0, put = 0;
            if (!ReadFile(reinterpret_cast<HANDLE>(source), buf.data(), DWORD(buf.size()), &got, nullptr))
                return Fail(ErrnoFromWin32(GetLastError()));
            if (got == 0)
                break;
            if (!WriteFile(reinterpret_cast<HANDLE>(destination), buf.data(), got, &put, nullptr) || put != got)
                return Fail(ErrnoFromWin32(GetLastError()));
        }
        SetLastError(0);
        return 0;
    }

    uint32_t GetEUid() { return kUid; }
    uint32_t GetEGid() { return kGid; }
    int32_t LChflags(const char*, uint32_t) { return Fail(ENOTSUP); }
    int32_t LChflagsCanSetHiddenFlag() { return 0; }

    struct Entry
    {
        const char* name;
        recomp::Function handler;
    };
    using namespace recomp::native;
    const Entry kPal[] = {
        { "SystemNative_ConvertErrorPlatformToPal", N<&ConvertErrorPlatformToPal> },
        { "SystemNative_ConvertErrorPalToPlatform", N<&ConvertErrorPalToPlatform> },
        { "SystemNative_StrErrorR", N<&StrErrorR> },
        { "SystemNative_GetNonCryptographicallySecureRandomBytes", N<&GetNonCryptographicallySecureRandomBytes> },
        { "SystemNative_Stat2", N<&Stat2> }, { "SystemNative_LStat2", N<&LStat2> }, { "SystemNative_FStat2", N<&FStat2> },
        { "SystemNative_OpenDir", N<&OpenDir> }, { "SystemNative_GetReadDirRBufferSize", N<&GetReadDirRBufferSize> },
        { "SystemNative_ReadDirR", N<&ReadDirR> }, { "SystemNative_CloseDir", N<&CloseDir> },
        { "SystemNative_MkDir", N<&MkDir> }, { "SystemNative_ChMod", N<&ChMod> }, { "SystemNative_RmDir", N<&RmDir> },
        { "SystemNative_Unlink", N<&Unlink> }, { "SystemNative_Rename", N<&Rename> }, { "SystemNative_Link", N<&Link> },
        { "SystemNative_Symlink", N<&Symlink> }, { "SystemNative_ReadLink", N<&ReadLink> },
        { "SystemNative_CopyFile", N<&CopyFile> }, { "SystemNative_GetEUid", N<&GetEUid> },
        { "SystemNative_GetEGid", N<&GetEGid> }, { "SystemNative_LChflags", N<&LChflags> },
        { "SystemNative_LChflagsCanSetHiddenFlag", N<&LChflagsCanSetHiddenFlag> },
    };
}

namespace recomp
{
    extern ElfImage* g_gameImage;

    // Binds the SystemNative_* imports of the game image (Unity 2021+ Android
    // class libraries); returns how many were bound.
    size_t RegisterPalImports()
    {
        size_t n = 0;
        for (const Entry& e : kPal)
            if (uint64_t a = g_gameImage->PltEntry(e.name))
            {
                RegisterImport(a, e.handler);
                n++;
            }
        if (n)
            Log("Windows ClassLibraryPAL: %zu SystemNative_* imports bound", n);
        return n;
    }
}
