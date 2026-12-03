#include "engine/audio.hpp"
#include <shellapi.h>
#include <objbase.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    using namespace presence;
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    if (argc != 4) {
        LocalFree(argv);
        return 1;
    }
    const DWORD pid = wcstoul(argv[1], nullptr, 10);
    const uint64_t generation = _wcstoui64(argv[2], nullptr, 10);
    const auto eventName = localObjectName(L"audio-done-" + std::wstring(argv[1]) + L"-" + argv[2] + L"-" + argv[3]);
    LocalFree(argv);
    Handle parent(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    Handle done(OpenEventW(SYNCHRONIZE, FALSE, eventName.c_str()));
    FILETIME created{}, ended{}, kernel{}, user{};
    if (parent && (!GetProcessTimes(parent.get(), &created, &ended, &kernel, &user) ||
                   ((uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime) != generation))
        parent.reset();
    if (parent && !done) return 0;
    const HANDLE events[]{done.get(), parent.get()};
    if (parent && WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) return 0;
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        restoreAudioJournal();
        CoUninitialize();
    }
    return 0;
}
