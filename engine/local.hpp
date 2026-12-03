#pragma once

#include "engine/session.hpp"
#include <windows.h>
#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace presence {
namespace fs = std::filesystem;
inline constexpr wchar_t engineClass[] = L"PresenceOS.Engine.1";
inline constexpr wchar_t settingsClass[] = L"PresenceOS.Settings.1";
inline constexpr ULONG_PTR commandTag = 0x50534F31;
inline constexpr unsigned previewWidth = 360, previewHeight = 240;
inline constexpr unsigned sampleCount = 6, templateDimensions = 128;
inline constexpr unsigned deviceLimit = 12, historyLimit = 24, performanceLimit = 60;
inline constexpr unsigned peopleLimit = 12;

struct Box {
    float x{}, y{}, w{}, h{};
    bool contains(float px, float py) const {
        return px >= x && py >= y && px <= x + w && py <= y + h;
    }
};

struct Settings {
    uint32_t startup = 1, startHidden = 1, closeToTray = 1, automatic = 1;
    uint32_t absenceMs = 1500, normalFps = 3, gameFps = 2, authFps = 15, faceSeconds = 15;
    uint32_t powerOff = 1, mute = 1, gameMode = 0, autoGame = 1, history = 1;
    uint32_t recoveryKey = VK_OEM_PERIOD, recoveryCount = 5, nativeLockMinutes = 0;
    uint32_t width = 640, height = 480, rotation = 0, mirror = 1, similarity = 46;
    Box seat{.12f, .10f, .76f, .88f};
    wchar_t cameraId[512]{};
    uint32_t activeChallenge = 1;
};
bool valid(const Settings& settings);

struct CameraDevice { wchar_t name[80]{}, id[512]{}; };
struct HistoryEntry { wchar_t text[108]{}; };
struct Performance {
    double cpu = 0, ram = 0, latency = 0, fps = 0, authentication = 0, bodyMs = 0, trackMs = 0;
};
struct PersonDiagnostic { Box bounds; TrackId id = 0; float detection = 0, continuity = 0; };
struct Status {
    uint32_t protocol = 2;
    State state = State::Initializing;
    uint32_t enrolled = 0, paused = 0, game = 0, camera = 0, capable = 0;
    uint32_t enrollmentStep = 0, sampleReady = 0, deviceCount = 0, hasPreview = 0;
    uint32_t historyCount = 0, cpuHistoryCount = 0, synthetic = 0;
    float confidence = 0, similarity = -2;
    Box face, person;
    uint32_t personCount = 0, faceCount = 0, modelFlags = 0;
    TrackId trustedTrack = 0;
    Reason reason = Reason::None;
    Liveness liveness = Liveness::Unavailable;
    float liveScore = -1;
    std::array<PersonDiagnostic, peopleLimit> people{};
    std::array<Box, peopleLimit> faces{};
    Settings settings;
    Performance performance;
    std::array<double, performanceLimit> cpuHistory{};
    std::array<CameraDevice, deviceLimit> devices{};
    std::array<HistoryEntry, historyLimit> history{};
    wchar_t detail[240]{};
};
struct Preview {
    uint32_t width = 0, height = 0;
    std::array<uint32_t, previewWidth * previewHeight> pixels{};
};
struct Shared { Status status; Preview preview; };

enum class Action : uint32_t {
    Open, Pause, Resume, Lock, Retry, ToggleGame, Enroll, Sample, CancelEnroll,
    Delete, Test, Apply, PreviewOn, PreviewOff, ClearHistory, Exit
};
struct Command { Action action{}; Settings settings; };

template <size_t N> void copyText(wchar_t (&out)[N], std::wstring_view text) {
    const size_t length = (std::min)(text.size(), N - 1);
    text.copy(out, length);
    out[length] = 0;
}

class Handle {
public:
    explicit Handle(HANDLE handle = nullptr) : value_(handle) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return value_; }
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
    void reset(HANDLE handle = nullptr) {
        if (*this) CloseHandle(value_);
        value_ = handle;
    }
private:
    HANDLE value_;
};

class SharedChannel {
public:
    ~SharedChannel();
    bool open(bool writer);
    void publish(const Status& status, const Preview* preview);
    bool read(Status& status, Preview* preview);
private:
    Handle mapping_, mutex_;
    Shared* view_ = nullptr;
};

fs::path executableDirectory();
fs::path dataDirectory();
bool writeProtected(const fs::path& path, std::span<const uint8_t> bytes);
std::vector<uint8_t> readProtected(const fs::path& path, size_t maxSize);
bool atomicWrite(const fs::path& path, std::span<const uint8_t> bytes);
std::vector<uint8_t> readFile(const fs::path& path, size_t limit);
Settings loadSettings(bool& corrupt);
bool saveSettings(const Settings& settings);
std::vector<float> loadTemplates(bool& corrupt);
bool saveTemplates(std::span<const float> templates);
bool setStartup(bool enabled);
std::wstring localObjectName(std::wstring_view suffix);
bool sameUserAndSession(HWND window);
HWND settingsWindow();
bool sendCommand(HWND sender, Action action, const Settings* settings = nullptr);
bool launch(const fs::path& path, std::wstring_view arguments = {});
} // namespace presence
