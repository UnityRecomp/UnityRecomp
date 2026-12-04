#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <filesystem>
#include <string>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    wchar_t exe[32768];
    DWORD length = GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe)));
    if (!length || length >= std::size(exe))
        return 1;
    const auto folder = std::filesystem::path(std::wstring(exe, length)).parent_path();
    const auto game = folder / L"TempleRun.exe";
    const auto logs = folder / L"logs";
    std::error_code error;
    std::filesystem::create_directories(logs, error);
    const auto log = logs / L"Player.log";
    std::wstring args = L"\"" + game.wstring() + L"\" -screen-fullscreen 0 -window-mode windowed -logFile \"" +
                        log.wstring() + L"\"";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(game.c_str(), args.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        folder.c_str(), &startup, &process))
    {
        const std::wstring message = L"Não foi possível iniciar o Temple Run. Erro Windows " + std::to_wstring(GetLastError());
        MessageBoxW(nullptr, message.c_str(), L"Temple Run PC", MB_OK | MB_ICONERROR);
        return 1;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return 0;
}
