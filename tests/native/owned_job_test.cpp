// Windows process-tree lifetime and dedicated stdout IPC for an owned helper.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
    struct Close { void operator()(void* h) const { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } };
    using Handle = std::unique_ptr<void, Close>;

    void Check(bool ok, const char* message)
    {
        printf("%s %s\n", ok ? "PASS" : "FAIL", message);
        if (!ok) exit(1);
    }

    std::wstring Self()
    {
        wchar_t path[32768]{};
        DWORD used = GetModuleFileNameW(nullptr, path, DWORD(std::size(path)));
        if (!used || used >= std::size(path)) exit(2);
        return {path, used};
    }

    std::wstring Command(const std::wstring& executable, const wchar_t* mode)
    {
        return L"\"" + executable + L"\" " + mode;
    }
}

int wmain(int argc, wchar_t** argv)
{
    const auto executable = Self();
    if (argc == 2 && wcscmp(argv[1], L"--grandchild") == 0)
    {
        Sleep(30000);
        return 0;
    }
    if (argc == 2 && wcscmp(argv[1], L"--child") == 0)
    {
        STARTUPINFOW start{};
        start.cb = sizeof start;
        PROCESS_INFORMATION grandchild{};
        auto command = Command(executable, L"--grandchild");
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW, nullptr, nullptr, &start, &grandchild))
            return 3;
        Handle thread(grandchild.hThread), process(grandchild.hProcess);
        const DWORD frame[] = {GetCurrentProcessId(), grandchild.dwProcessId};
        DWORD sent = 0;
        if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), frame, sizeof frame, &sent, nullptr) ||
            sent != sizeof frame) return 4;
        Sleep(30000);
        return 0;
    }

    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    Check(job && SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits),
          "created a private job with kill-on-close");
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE readPipe{}, writePipe{};
    Check(CreatePipe(&readPipe, &writePipe, &inherit, 0) &&
          SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0), "created a one-way stdout pipe");
    Handle reader(readPipe), writer(writePipe);
    Handle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                            OPEN_EXISTING, 0, nullptr));
    Check(input && input.get() != INVALID_HANDLE_VALUE, "opened isolated stdin");

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
    std::vector<uint8_t> storage(size);
    auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    Check(InitializeProcThreadAttributeList(attributes, 2, 0, &size), "initialized process attributes");
    HANDLE handles[] = {input.get(), writer.get()};
    HANDLE jobs[] = {job.get()};
    Check(UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof handles, nullptr, nullptr) &&
          UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, jobs, sizeof jobs, nullptr, nullptr),
          "restricted inherited handles and attached the job during creation");
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof start;
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdInput = input.get();
    start.StartupInfo.hStdOutput = start.StartupInfo.hStdError = writer.get();
    start.lpAttributeList = attributes;
    PROCESS_INFORMATION child{};
    auto command = Command(executable, L"--child");
    const BOOL created = CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &start.StartupInfo, &child);
    DeleteProcThreadAttributeList(attributes);
    Check(created != FALSE, "launched only the owned helper");
    Handle childThread(child.hThread), childProcess(child.hProcess);
    writer.reset();
    DWORD frame[2]{}, count = 0, available = 0;
    const auto end = GetTickCount64() + 3000;
    while (PeekNamedPipe(reader.get(), nullptr, 0, nullptr, &available, nullptr) &&
           available < sizeof frame && GetTickCount64() < end) Sleep(10);
    Check(available == sizeof frame && ReadFile(reader.get(), frame, sizeof frame, &count, nullptr) &&
          count == sizeof frame && frame[0] == child.dwProcessId, "read bounded IPC from the expected process");
    Handle grandchild(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, frame[1]));
    BOOL childInJob = FALSE, grandchildInJob = FALSE;
    Check(grandchild && IsProcessInJob(childProcess.get(), job.get(), &childInJob) && childInJob &&
          IsProcessInJob(grandchild.get(), job.get(), &grandchildInJob) && grandchildInJob,
          "child and grandchild belong to the private job");
    job.reset();
    Check(WaitForSingleObject(childProcess.get(), 3000) == WAIT_OBJECT_0 &&
          WaitForSingleObject(grandchild.get(), 3000) == WAIT_OBJECT_0,
          "closing our job terminates the owned tree");
}
