#pragma once

#include "engine/audio.hpp"
#include <atomic>
#include <thread>

namespace presence {
inline constexpr UINT emergencyMessage = WM_APP + 7;
class Protection {
public:
    explicit Protection(HWND owner);
    ~Protection();
    bool enter(const Settings& settings);
    void leave();
    bool topologyChanged();
    void maintain();
    void prompt(std::wstring_view text);
    bool active() const { return !overlays_.empty(); }
    bool audioOk() const { return audioOk_; }
private:
    struct Monitor { RECT bounds; };
    static BOOL CALLBACK addMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM pointer);
    static LRESULT CALLBACK keyboard(int code, WPARAM event, LPARAM detail);
    static LRESULT CALLBACK mouse(int code, WPARAM event, LPARAM detail);
    static LRESULT CALLBACK surface(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    bool startInput();
    void stopInput();
    bool cover();
    void monitorPower(bool on);

    HWND owner_;
    std::vector<HWND> overlays_;
    Handle inputReady_, inputStop_;
    std::thread inputThread_;
    Settings settings_;
    std::wstring prompt_;
    AudioLease audio_;
    RecoverySequence sequence_;
    std::array<bool, 256> held_{}, passed_{};
    bool audioOk_ = true;
    bool powerRequested_ = false;
    std::atomic_bool inputOk_{false};
    inline static thread_local Protection* current_ = nullptr;
};
bool fullscreenApplication(HWND exclude1, HWND exclude2);
}
