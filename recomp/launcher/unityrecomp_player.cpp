// Launcher of the official Windows Unity player (UnityRecomp).
//
// Unity's WindowsPlayer.exe is a stub that calls UnityMain exported by
// UnityPlayer.dll; this launcher does the same, and in between applies the
// per-folder isolation (isolation_hooks.inc) when unityrecomp_isolate.cfg is present,
// so it is in place before the player reads any user data or PlayerPrefs.
// It must be named <Game>.exe: the player finds <Game>_Data by the executable's name.
#include "isolation_hooks.inc"

#include <fstream>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR commandLine, int show)
{
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe, n);
    dir = dir.substr(0, dir.find_last_of(L"\\/"));

    HMODULE player = LoadLibraryW((dir + L"\\UnityPlayer.dll").c_str());
    if (!player)
    {
        MessageBoxW(nullptr, L"UnityPlayer.dll was not found next to the executable.", L"UnityRecomp", MB_ICONERROR);
        return 1;
    }
    using Main = int(__cdecl*)(HINSTANCE, HINSTANCE, LPWSTR, int);
    auto unityMain = reinterpret_cast<Main>(GetProcAddress(player, "UnityMain"));
    if (!unityMain)
    {
        MessageBoxW(nullptr, L"UnityPlayer.dll does not export UnityMain.", L"UnityRecomp", MB_ICONERROR);
        return 1;
    }
    if (GetFileAttributesW((dir + L"\\unityrecomp_isolate.cfg").c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        std::wstring summary = InstallIsolation(player, dir);
        SetEnvironmentVariableW(L"DUR_ISOLATED", L"1");
        std::wofstream log(dir + L"\\unityrecomp_launcher.log");
        log << L"isolation: " << summary << L"\n";
    }
    return unityMain(instance, previous, commandLine, show);
}
