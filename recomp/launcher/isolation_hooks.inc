// Per-folder isolation of the Unity player's persistent data (UnityRecomp).
//
// With unityrecomp_isolate.cfg next to the game's .exe, everything the official
// UnityPlayer.dll keeps per user goes inside the game folder instead of the
// user's profile, so two copies of the same game (e.g. a test copy) never
// share saves, caches or PlayerPrefs:
//   Application.persistentDataPath   %USERPROFILE%\AppData\LocalLow\<company>\<product>
//                                    -> <game>\userdata\LocalLow\<company>\<product>
//   local app data / caches          -> <game>\userdata\Local
//   PlayerPrefs (registry)           HKCU\Software\<company>\<product>
//                                    -> HKCU\Software\UnityRecomp\Isolated\<folder tag>\<company>\<product>
// Only UnityPlayer.dll's own imports are redirected, in memory, by the launcher
// (unityrecomp_player.cpp) before UnityMain runs -- before the player reads anything --
// so no file is modified and the rest of the process is untouched.
#include <cstdio>
#include <cwchar>
#include <string>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <knownfolders.h>
#include <shlobj.h>

namespace
{
    std::wstring g_root;  // <game>\userdata
    std::wstring g_regPrefix;  // Software\UnityRecomp\Isolated\<tag>\  .
    decltype(&SHGetKnownFolderPath) g_knownFolder;
    decltype(&SHGetFolderPathW) g_folderPath;
    decltype(&RegCreateKeyExW) g_createKeyEx;
    decltype(&RegCreateKeyW) g_createKey;
    decltype(&RegOpenKeyExW) g_openKeyEx;

    // first redirection of each kind, appended to <game>\unityrecomp_launcher.log (evidence that it applies)
    void Note(const wchar_t* kind, const std::wstring& what)
    {
        static volatile LONG seen[8];
        int k = kind[0] == L'K' ? 0 : kind[0] == L'F' ? 1 : kind[0] == L'C' ? 2 : 3;
        if (InterlockedExchange(&seen[k], 1))
            return;
        FILE* f = nullptr;
        if (_wfopen_s(&f, (g_root.substr(0, g_root.size() - 9) + L"\\unityrecomp_launcher.log").c_str(), L"a, ccs=UTF-8") == 0 && f)
        {
            fwprintf(f, L"first redirected %s: %s\n", kind, what.c_str());
            fclose(f);
        }
    }

    const wchar_t* Redirect(REFKNOWNFOLDERID id)
    {
        if (IsEqualGUID(id, FOLDERID_LocalAppDataLow))
            return L"LocalLow";
        if (IsEqualGUID(id, FOLDERID_LocalAppData))
            return L"Local";
        if (IsEqualGUID(id, FOLDERID_RoamingAppData))
            return L"Roaming";
        return nullptr;
    }

    std::wstring Dir(const wchar_t* sub)
    {
        std::wstring d = g_root + L"\\" + sub;
        CreateDirectoryW(g_root.c_str(), nullptr);
        CreateDirectoryW(d.c_str(), nullptr);
        return d;
    }

    HRESULT WINAPI KnownFolder(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR* path)
    {
        if (const wchar_t* sub = Redirect(id))
        {
            std::wstring d = Dir(sub);
            Note(L"Known folder", d);
            size_t bytes = (d.size() + 1) * sizeof(wchar_t);
            *path = static_cast<PWSTR>(CoTaskMemAlloc(bytes));
            if (!*path)
                return E_OUTOFMEMORY;
            memcpy(*path, d.c_str(), bytes);
            return S_OK;
        }
        return g_knownFolder(id, flags, token, path);
    }

    HRESULT WINAPI FolderPath(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPWSTR path)
    {
        const wchar_t* sub = nullptr;
        switch (csidl & 0xFF)
        {
        case CSIDL_LOCAL_APPDATA: sub = L"Local"; break;
        case CSIDL_APPDATA: sub = L"Roaming"; break;
        }
        if (sub)
        {
            wcsncpy_s(path, MAX_PATH, Dir(sub).c_str(), _TRUNCATE);
            Note(L"Folder (CSIDL)", path);
            return S_OK;
        }
        return g_folderPath(hwnd, csidl, token, flags, path);
    }

    // HKCU\Software\... -> HKCU\Software\UnityRecomp\Isolated\<tag>\...
    bool Remap(HKEY key, LPCWSTR sub, std::wstring& out)
    {
        if (key != HKEY_CURRENT_USER || !sub || _wcsnicmp(sub, L"Software\\", 9) != 0)
            return false;
        out = g_regPrefix + (sub + 9);
        Note(L"Registry key", out);
        return true;
    }

    LSTATUS WINAPI CreateKeyEx(HKEY key, LPCWSTR sub, DWORD reserved, LPWSTR cls, DWORD options, REGSAM sam,
                               const LPSECURITY_ATTRIBUTES sa, PHKEY result, LPDWORD disposition)
    {
        std::wstring m;
        return g_createKeyEx(key, Remap(key, sub, m) ? m.c_str() : sub, reserved, cls, options, sam, sa, result, disposition);
    }

    LSTATUS WINAPI CreateKey(HKEY key, LPCWSTR sub, PHKEY result)
    {
        std::wstring m;
        return g_createKey(key, Remap(key, sub, m) ? m.c_str() : sub, result);
    }

    LSTATUS WINAPI OpenKeyEx(HKEY key, LPCWSTR sub, DWORD options, REGSAM sam, PHKEY result)
    {
        std::wstring m;
        return g_openKeyEx(key, Remap(key, sub, m) ? m.c_str() : sub, options, sam, result);
    }

    // Replaces `name` in `module`'s import address table; returns the original.
    void* PatchImport(HMODULE module, const char* dll, const char* name, void* replacement)
    {
        auto* base = reinterpret_cast<uint8_t*>(module);
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); dir.VirtualAddress && imp->Name; imp++)
        {
            if (_stricmp(reinterpret_cast<char*>(base + imp->Name), dll) != 0)
                continue;
            auto* names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
            auto* addrs = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
            for (; names->u1.AddressOfData; names++, addrs++)
            {
                if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                    continue;
                auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
                if (strcmp(reinterpret_cast<char*>(ibn->Name), name) != 0)
                    continue;
                void* original = reinterpret_cast<void*>(addrs->u1.Function);
                DWORD old;
                VirtualProtect(&addrs->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
                addrs->u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
                VirtualProtect(&addrs->u1.Function, sizeof(void*), old, &old);
                return original;
            }
        }
        return nullptr;
    }

}

// Redirects UnityPlayer.dll's per-user data and PlayerPrefs (see the top of
// this file). Call after loading UnityPlayer.dll and before UnityMain.
std::wstring InstallIsolation(HMODULE player, const std::wstring& dir)
{
    g_root = dir + L"\\userdata";
    // a stable tag per game folder: two copies of the same game never share PlayerPrefs
    unsigned long h = 5381;
    for (wchar_t c : dir)
        h = h * 33 + towlower(c);
    wchar_t tag[32];
    swprintf(tag, 32, L"%08lx", h);
    g_regPrefix = std::wstring(L"Software\\UnityRecomp\\Isolated\\") + tag + L"\\";
    g_knownFolder = reinterpret_cast<decltype(g_knownFolder)>(PatchImport(player, "SHELL32.dll", "SHGetKnownFolderPath", reinterpret_cast<void*>(&KnownFolder)));
    g_folderPath = reinterpret_cast<decltype(g_folderPath)>(PatchImport(player, "SHELL32.dll", "SHGetFolderPathW", reinterpret_cast<void*>(&FolderPath)));
    g_createKeyEx = reinterpret_cast<decltype(g_createKeyEx)>(PatchImport(player, "ADVAPI32.dll", "RegCreateKeyExW", reinterpret_cast<void*>(&CreateKeyEx)));
    g_createKey = reinterpret_cast<decltype(g_createKey)>(PatchImport(player, "ADVAPI32.dll", "RegCreateKeyW", reinterpret_cast<void*>(&CreateKey)));
    g_openKeyEx = reinterpret_cast<decltype(g_openKeyEx)>(PatchImport(player, "ADVAPI32.dll", "RegOpenKeyExW", reinterpret_cast<void*>(&OpenKeyEx)));
    return L"data in " + g_root + L", PlayerPrefs under HKCU\\" + g_regPrefix + L" (folders " +
           (g_knownFolder && g_folderPath ? L"redirected" : L"NOT redirected") + L", registry " +
           (g_createKeyEx && g_openKeyEx ? L"redirected" : L"NOT redirected") + L")";
}
