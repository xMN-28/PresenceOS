#include "engine/local.hpp"
#include <ole2.h>
#include <UIAutomation.h>
#include <wrl/client.h>
#include <iostream>
#include <stdexcept>

namespace {
using namespace presence;
using Microsoft::WRL::ComPtr;
LRESULT CALLBACK senderProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    return DefWindowProcW(window, message, wp, lp);
}
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template <typename Fn> bool waitFor(Fn test, std::chrono::milliseconds timeout = 9s) {
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (test()) return true;
        Sleep(50);
    }
    return false;
}
class Navigation {
public:
    explicit Navigation(HWND window) {
        if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&automation_))) ||
            FAILED(automation_->ElementFromHandle(window, &root_)))
            throw std::runtime_error("WinUI automation is unavailable.");
    }
    bool select(const wchar_t* name) {
        auto target = item(name);
        if (!target) return false;
        return SUCCEEDED(target->Select());
    }
    bool selected(const wchar_t* name) {
        auto target = item(name);
        BOOL state = FALSE;
        return target && SUCCEEDED(target->get_CurrentIsSelected(&state)) && state;
    }
private:
    ComPtr<IUIAutomationSelectionItemPattern> item(const wchar_t* name) {
        VARIANT value{};
        value.vt = VT_BSTR;
        value.bstrVal = SysAllocString(name);
        ComPtr<IUIAutomationCondition> condition;
        const auto found = automation_->CreatePropertyCondition(UIA_NamePropertyId, value, &condition);
        VariantClear(&value);
        ComPtr<IUIAutomationElementArray> collection;
        if (FAILED(found) || FAILED(root_->FindAll(TreeScope_Descendants, condition.Get(), &collection))) return {};
        int count = 0;
        collection->get_Length(&count);
        for (int i = 0; i < count; ++i) {
            ComPtr<IUIAutomationElement> item;
            if (FAILED(collection->GetElement(i, &item))) continue;
            ComPtr<IUIAutomationSelectionItemPattern> pattern;
            if (SUCCEEDED(item->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&pattern))) && pattern)
                return pattern;
        }
        return {};
    }
    ComPtr<IUIAutomation> automation_;
    ComPtr<IUIAutomationElement> root_;
};
struct TestDesktop {
    HDESK prior = nullptr, desktop = nullptr;
    bool open() {
        prior = GetThreadDesktop(GetCurrentThreadId());
        const auto name = L"PresenceOS-UI-Test-" + std::to_wstring(GetCurrentProcessId());
        desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        return desktop && SetThreadDesktop(desktop);
    }
    ~TestDesktop() {
        if (!desktop) return;
        if (prior) SetThreadDesktop(prior);
        CloseDesktop(desktop);
    }
};
}
int wmain(int count, wchar_t** values) {
    if (FindWindowW(engineClass, nullptr) || FindWindowW(settingsClass, nullptr)) {
        std::cerr << "Exit an existing PresenceOS session before this smoke test.\n";
        return 1;
    }
    const bool camera = count > 1 && std::wstring_view(values[1]) == L"--camera";
    const bool interactive = camera || (count > 1 && std::wstring_view(values[1]) == L"--interactive-synthetic");
    TestDesktop isolated;
    if (!interactive && !isolated.open()) {
        std::cerr << "Could not create a separate desktop for synthetic testing.\n";
        return 1;
    }
    const auto resultFile = fs::temp_directory_path() /
        (L"PresenceOS-UI-Test-" + std::to_wstring(GetCurrentProcessId()) + L".txt");
    if (!interactive) SetEnvironmentVariableW(L"PRESENCEOS_UI_TEST_RESULT", resultFile.c_str());
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    const fs::path directory = count > 2 ? fs::path(values[2]) : executableDirectory();
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = senderProc;
    cls.lpszClassName = L"PresenceOS.TestPeer";
    RegisterClassW(&cls);
    const HWND sender = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0,
                                        HWND_MESSAGE, nullptr, instance, nullptr);
    if (!sender) return 1;
    int code = 0;
    try {
        require(launch(directory / L"PresenceOS.exe", camera ? L"--diagnostic-camera" : L"--diagnostic"),
                "Could not start engine.");
        SharedChannel connection;
        Status state;
        if (!interactive) {
            std::string result;
            require(waitFor([&] {
                const auto bytes = readFile(resultFile, 4096);
                if (!bytes.empty()) result.assign(bytes.begin(), bytes.end());
                return !result.empty();
            }, 30s), "WinUI did not finish its isolated native-control test.");
            std::cout << result << '\n';
            require(result.starts_with("PASS "), "WinUI native-control test failed.");
            require(waitFor([&] {
                return !settingsWindow() && FindWindowW(engineClass, nullptr) && connection.open(false) &&
                    connection.read(state, nullptr) && !state.camera && !state.hasPreview;
            }), "Closing WinUI must end preview while keeping the tray engine running.");
            std::cout << "WinUI navigation, controls, theme, synthetic preview and tray lifecycle passed.\n";
        } else {
        HWND ui = nullptr;
        require(waitFor([&] {
            ui = settingsWindow();
            return ui && IsWindowVisible(ui) && connection.open(false) && connection.read(state, nullptr);
        }), "Engine or settings window failed to publish initial status.");
        Navigation navigation(ui);
        require(waitFor([&] { return navigation.selected(L"Overview"); }), "Overview must be selected on startup.");
        require(navigation.select(L"Protection") && waitFor([&] {
            return navigation.selected(L"Protection") && !navigation.selected(L"Overview");
        }), "WinUI must highlight only the active page.");
        require(state.state == State::Unenrolled && !state.camera, "Unenrolled engine should start camera idle.");
        HWND initial = FindWindowW(engineClass, nullptr);
        require(sendCommand(sender, Action::Pause), "Pause command rejected.");
        require(waitFor([&] { return connection.read(state, nullptr) && state.state == State::Paused; }),
                "Pause did not propagate through IPC.");
        require(sendCommand(sender, Action::Resume), "Resume command rejected.");
        require(waitFor([&] { return connection.read(state, nullptr) && state.state == State::Unenrolled; }),
                "Resume did not return to setup.");
        {
            require(navigation.select(L"Camera & seating") && waitFor([&] {
                return navigation.selected(L"Camera & seating") && !navigation.selected(L"Protection");
            }), "Camera nav failed to clear the previous selected item.");
            Preview preview;
            require(waitFor([&] { return connection.read(state, &preview) && state.camera && preview.width > 0; }),
                    "Camera page did not render a fresh preview.");
            std::cout << (camera ? "Live" : "Synthetic") << " preview: " << preview.width << "x" << preview.height << '\n';
            double totalCpu = 0, peakCpu = 0, totalRam = 0, peakRam = 0;
            unsigned samples = 0;
            const auto deadline = Clock::now() + 16s;
            while (samples < 5 && Clock::now() < deadline) {
                Sleep(2050);
                if (!connection.read(state, &preview)) continue;
                require(state.camera && state.hasPreview, "Preview lease did not remain active.");
                totalCpu += state.performance.cpu;
                peakCpu = std::max(peakCpu, state.performance.cpu);
                totalRam += state.performance.ram;
                peakRam = std::max(peakRam, state.performance.ram);
                ++samples;
            }
            require(samples == 5, "Timed out sampling engine performance.");
            std::cout << (camera ? "Live" : "Synthetic") << " setup preview engine (" << samples << " samples): CPU mean "
                      << totalCpu / samples << "%, peak " << peakCpu << "%; RAM mean "
                      << totalRam / samples << " MiB, peak " << peakRam << " MiB; latest inference "
                      << state.performance.latency << " ms at " << state.performance.fps << " FPS.\n";
            for (int i = 0; i < 2; ++i) {
                require(navigation.select(L"Overview"), "Could not select Overview.");
                require(waitFor([&] { return connection.read(state, nullptr) && !state.camera && !state.hasPreview; }),
                        "Leaving camera settings did not end capture.");
                Sleep(450);
                require(connection.read(state, nullptr) && !state.camera && !state.hasPreview,
                        "An in-flight frame restored stale camera status.");
                require(navigation.select(L"Camera & seating"), "Could not select camera.");
                require(waitFor([&] { return connection.read(state, &preview) && state.camera && preview.width > 0; }),
                        "Returning to camera settings did not reopen capture.");
            }
        }
        PostMessageW(ui, WM_CLOSE, 0, 0);
        require(waitFor([&] {
            return !settingsWindow() && connection.read(state, nullptr) &&
                   !state.hasPreview && !state.camera;
        }), "Closing settings should end the preview lease.");
        require(FindWindowW(engineClass, nullptr) == initial, "Closing settings exited the engine.");
        require(launch(directory / L"PresenceOS.exe", L"--diagnostic"), "Second launch failed.");
        require(waitFor([] { return settingsWindow() != nullptr; }),
                "Second launch did not reopen existing engine settings.");
        require(FindWindowW(engineClass, nullptr) == initial, "Second launch replaced the engine.");
        std::cout << "WinUI selection, local IPC, preview closure, pause/resume and single-instance checks passed.\n";
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        code = 1;
    }
    sendCommand(sender, Action::Exit);
    if (!waitFor([] { return FindWindowW(engineClass, nullptr) == nullptr; })) {
        std::cerr << "The diagnostic engine did not stop.\n";
        code = 1;
    }
    DestroyWindow(sender);
    std::error_code error;
    fs::remove(resultFile, error);
    return code;
}
