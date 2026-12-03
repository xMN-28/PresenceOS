#include "engine/protection.hpp"
#include <dwmapi.h>
#include <cmath>

namespace presence {
namespace { constexpr wchar_t overlayClass[] = L"PresenceOS.PrivacySurface.1"; }

Protection::Protection(HWND owner) : owner_(owner) {
    WNDCLASSW cls{};
    cls.lpfnWndProc = surface;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    cls.lpszClassName = overlayClass;
    RegisterClassW(&cls);
}
Protection::~Protection() { leave(); }

BOOL CALLBACK Protection::addMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM pointer) {
    MONITORINFO info{sizeof(info)};
    if (GetMonitorInfoW(monitor, &info))
        reinterpret_cast<std::vector<Monitor>*>(pointer)->push_back({info.rcMonitor});
    return TRUE;
}
LRESULT CALLBACK Protection::surface(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_NCCREATE:
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(
            reinterpret_cast<const CREATESTRUCTW*>(lParam)->lpCreateParams));
        return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        RECT bounds{};
        GetClientRect(window, &bounds);
        FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        auto* guard = reinterpret_cast<Protection*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (guard && !guard->prompt_.empty()) {
            const int size = MulDiv(24, GetDpiForWindow(window), 96);
            HFONT font = CreateFontW(-size, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI Variable Text");
            const auto previous = SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(237, 240, 245));
            DrawTextW(dc, guard->prompt_.c_str(), -1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, previous); DeleteObject(font);
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_CLOSE: return 0;
    case WM_SETCURSOR: SetCursor(nullptr); return TRUE;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATEANDEAT;
    default: return DefWindowProcW(window, message, wParam, lParam);
    }
}
bool Protection::cover() {
    std::vector<Monitor> monitors;
    if (!EnumDisplayMonitors(nullptr, nullptr, addMonitor, reinterpret_cast<LPARAM>(&monitors)) ||
        monitors.empty()) return false;
    std::vector<HWND> newWindows;
    for (const auto& monitor : monitors) {
        const auto& r = monitor.bounds;
        HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            overlayClass, L"PresenceOS privacy screen", WS_POPUP, r.left, r.top,
            r.right - r.left, r.bottom - r.top, nullptr, nullptr, GetModuleHandleW(nullptr), this);
        if (!window || !SetWindowPos(window, HWND_TOPMOST, r.left, r.top, r.right - r.left,
                                    r.bottom - r.top, SWP_SHOWWINDOW | SWP_NOACTIVATE)) {
            if (window) DestroyWindow(window);
            for (HWND created : newWindows) DestroyWindow(created);
            return false;
        }
        UpdateWindow(window);
        newWindows.push_back(window);
    }
    for (HWND window : overlays_) DestroyWindow(window);
    overlays_ = std::move(newWindows);
    return true;
}
void Protection::prompt(std::wstring_view text) {
    if (text != L"Face the camera again." && !text.starts_with(L"Turn slightly to your ")) text = {};
    if (prompt_ == text) return;
    prompt_ = text;
    if (!prompt_.empty() && powerRequested_) monitorPower(true);
    for (auto window : overlays_) InvalidateRect(window, nullptr, FALSE);
}
bool Protection::enter(const Settings& settings) {
    if (active()) return true;
    settings_ = settings;
    sequence_.reset();
    held_.fill(false);
    passed_.fill(false);
    if (!cover() || !startInput()) {
        leave();
        return false;
    }
    audioOk_ = !settings_.mute || audio_.acquire();
    if (settings_.powerOff) {
        monitorPower(false);
        powerRequested_ = true;
    }
    return true;
}
void Protection::leave() {
    if (powerRequested_) monitorPower(true);
    powerRequested_ = false;
    stopInput();
    for (HWND window : overlays_) DestroyWindow(window);
    overlays_.clear();
    prompt_.clear();
    audio_.release();
}
bool Protection::startInput() {
    inputOk_ = false;
    inputReady_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    inputStop_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!inputReady_ || !inputStop_) return false;
    HDESK desktop = GetThreadDesktop(GetCurrentThreadId());
    if (!desktop) return false;
    try {
        inputThread_ = std::thread([this, desktop] {
            HHOOK keyHook = nullptr, mouseHook = nullptr;
            if (SetThreadDesktop(desktop)) {
                MSG message{};
                PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
                current_ = this;
                const HINSTANCE module = GetModuleHandleW(nullptr);
                keyHook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard, module, 0);
                if (keyHook) mouseHook = SetWindowsHookExW(WH_MOUSE_LL, mouse, module, 0);
            }
            inputOk_ = keyHook && mouseHook;
            SetEvent(inputReady_.get());
            const HANDLE stop = inputStop_.get();
            while (inputOk_ &&
                   MsgWaitForMultipleObjects(1, &stop, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
                MSG message{};
                while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT &&
                       PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
            if (mouseHook) UnhookWindowsHookEx(mouseHook);
            if (keyHook) UnhookWindowsHookEx(keyHook);
            current_ = nullptr;
        });
    } catch (const std::system_error&) {
        return false;
    }
    return WaitForSingleObject(inputReady_.get(), 1000) == WAIT_OBJECT_0 && inputOk_;
}
void Protection::stopInput() {
    if (inputStop_) SetEvent(inputStop_.get());
    if (inputThread_.joinable()) inputThread_.join();
    inputReady_.reset();
    inputStop_.reset();
}
bool Protection::topologyChanged() { return !active() || cover(); }
void Protection::maintain() {
    if (!active()) return;
    for (HWND window : overlays_)
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (settings_.mute && audioOk_) audioOk_ = audio_.refresh();
}
void Protection::monitorPower(bool on) {
    if (on) SetThreadExecutionState(ES_DISPLAY_REQUIRED);
    SendNotifyMessageW(HWND_BROADCAST, WM_SYSCOMMAND, SC_MONITORPOWER, on ? -1 : 2);
}
LRESULT CALLBACK Protection::keyboard(int code, WPARAM event, LPARAM detail) {
    auto* guard = current_;
    if (code < 0 || !guard) return CallNextHookEx(nullptr, code, event, detail);
    const unsigned vk = reinterpret_cast<const KBDLLHOOKSTRUCT*>(detail)->vkCode;
    if (vk >= guard->held_.size()) return 1;
    const bool down = event == WM_KEYDOWN || event == WM_SYSKEYDOWN;
    const bool first = down && !guard->held_[vk];
    guard->held_[vk] = down;
    auto pressed = [&](int a, int b) {
        return guard->held_[a] || guard->held_[b] || (GetAsyncKeyState(a) & 0x8000) ||
               (GetAsyncKeyState(b) & 0x8000);
    };
    const bool control = pressed(VK_LCONTROL, VK_RCONTROL);
    const bool alt = pressed(VK_LMENU, VK_RMENU);
    const bool shift = pressed(VK_LSHIFT, VK_RSHIFT);
    const bool windows = pressed(VK_LWIN, VK_RWIN);
    if (first && ((control && alt && vk == VK_F12) ||
                  (!control && !alt && !windows && !shift &&
                   guard->sequence_.press(vk, guard->settings_.recoveryKey,
                                          guard->settings_.recoveryCount, Clock::now())))) {
        PostMessageW(guard->owner_, emergencyMessage, 0, 0);
        return 1;
    }
    if (first && (control || alt || windows || shift)) guard->sequence_.reset();
    const bool modifier = vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU ||
        (vk >= VK_LSHIFT && vk <= VK_RMENU) || vk == VK_LWIN || vk == VK_RWIN;
    const bool accessibility = windows && (vk == 'U' || vk == VK_ADD || vk == VK_SUBTRACT ||
        vk == VK_ESCAPE || (control && vk == VK_RETURN));
    const bool pass = modifier || (windows && vk == 'L') || accessibility ||
                      (control && shift && vk == VK_ESCAPE) || (control && alt && vk == VK_DELETE);
    if (down) guard->passed_[vk] = pass;
    const bool forward = pass || (!down && guard->passed_[vk]);
    if (!down) guard->passed_[vk] = false;
    return forward ? CallNextHookEx(nullptr, code, event, detail) : 1;
}
LRESULT CALLBACK Protection::mouse(int code, WPARAM event, LPARAM detail) {
    return code >= 0 && current_ ? 1 : CallNextHookEx(nullptr, code, event, detail);
}
bool fullscreenApplication(HWND exclude1, HWND exclude2) {
    HWND window = GetForegroundWindow();
    if (!window || window == exclude1 || window == exclude2 || window == GetShellWindow() ||
        IsIconic(window) || !IsWindowVisible(window)) return false;
    RECT r{};
    MONITORINFO monitor{sizeof(monitor)};
    wchar_t name[100]{};
    GetClassNameW(window, name, static_cast<int>(std::size(name)));
    if (wcscmp(name, L"WorkerW") == 0 || wcscmp(name, L"Progman") == 0 ||
        wcscmp(name, overlayClass) == 0) return false;
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) &&
        !GetWindowRect(window, &r)) return false;
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONULL), &monitor)) return false;
    const auto& m = monitor.rcMonitor;
    return std::abs(r.left - m.left) <= 3 && std::abs(r.top - m.top) <= 3 &&
           std::abs(r.right - m.right) <= 3 && std::abs(r.bottom - m.bottom) <= 3;
}
}
