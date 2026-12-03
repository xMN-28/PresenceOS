#include "engine/protection.hpp"
#include <iostream>
#include <thread>

namespace {
struct Coverage {
    std::vector<RECT> monitors;
    std::vector<RECT> overlays;
};
BOOL CALLBACK monitor(HMONITOR, HDC, LPRECT bounds, LPARAM context) {
    reinterpret_cast<Coverage*>(context)->monitors.push_back(*bounds);
    return TRUE;
}
BOOL CALLBACK surface(HWND window, LPARAM context) {
    wchar_t className[80]{};
    RECT bounds{};
    GetClassNameW(window, className, static_cast<int>(std::size(className)));
    if (wcscmp(className, L"PresenceOS.PrivacySurface.1") == 0 && IsWindowVisible(window) &&
        (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) && GetWindowRect(window, &bounds))
        reinterpret_cast<Coverage*>(context)->overlays.push_back(bounds);
    return TRUE;
}
bool covered() {
    Coverage result;
    EnumDisplayMonitors(nullptr, nullptr, monitor, reinterpret_cast<LPARAM>(&result));
    EnumThreadWindows(GetCurrentThreadId(), surface, reinterpret_cast<LPARAM>(&result));
    if (result.monitors.empty() || result.monitors.size() != result.overlays.size()) return false;
    for (const auto& bounds : result.monitors)
        if (std::none_of(result.overlays.begin(), result.overlays.end(),
                         [&](const RECT& overlay) { return EqualRect(&bounds, &overlay); })) return false;
    std::cout << result.overlays.size() << " display(s) covered.\n";
    return true;
}
}

int main() {
    const auto name = L"PresenceOSProtectionTest-" + std::to_wstring(GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop) {
        std::cerr << "Cannot create an isolated desktop: " << GetLastError() << '\n';
        return 1;
    }
    bool ok = false;
    std::thread test([&] {
        if (!SetThreadDesktop(desktop)) return;
        if (!SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
        presence::Protection protection(nullptr);
        presence::Settings settings;
        settings.powerOff = settings.mute = 0;
        if (!protection.enter(settings) || !covered() || !protection.topologyChanged() || !covered()) return;
        protection.leave();
        Coverage result;
        EnumThreadWindows(GetCurrentThreadId(), surface, reinterpret_cast<LPARAM>(&result));
        ok = !protection.active() && result.overlays.empty();
    });
    test.join();
    CloseDesktop(desktop);
    if (!ok) {
        std::cerr << "Isolated desktop protection did not cover or release every display.\n";
        return 1;
    }
    std::cout << "Overlay placement, input hook installation, topology rebuild and release verified.\n";
    return 0;
}
