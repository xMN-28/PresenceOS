#include "engine/local.hpp"
#include <iomanip>
#include <locale>
#include <sstream>
#include <cstring>

namespace {
using namespace presence;
using Stream = std::wostringstream;
void string(Stream& out, std::wstring_view value) {
    out << L'"';
    for (const auto ch : value) {
        if (ch == L'"' || ch == L'\\') out << L'\\' << ch;
        else if (ch < 32) out << L' ';
        else out << ch;
    }
    out << L'"';
}
void bounds(Stream& out, Box box) {
    out << L'[' << box.x << L',' << box.y << L',' << box.w << L',' << box.h << L']';
}
constexpr auto wordCount = offsetof(Settings, seat) / sizeof(uint32_t);
static_assert(wordCount == 22);

std::wstring snapshot(const Status& s) {
    Stream out;
    out.imbue(std::locale::classic());
    out << L"{\"State\":" << static_cast<unsigned>(s.state) << L",\"Label\":";
    string(out, label(s.state));
    out << L",\"Reason\":"; string(out, reasonLabel(s.reason));
    out << L",\"Detail\":"; string(out, s.detail);
    out << L",\"CameraId\":"; string(out, s.settings.cameraId);
    out << L",\"TrustedTrack\":" << s.trustedTrack << L",\"EnrollmentStep\":" << s.enrollmentStep
        << L",\"Liveness\":" << static_cast<unsigned>(s.liveness) << L",\"LiveScore\":" << s.liveScore
        << L",\"Similarity\":" << s.similarity << L",\"Models\":" << s.modelFlags
        << L",\"Enrolled\":" << (s.enrolled ? L"true" : L"false")
        << L",\"Paused\":" << (s.paused ? L"true" : L"false")
        << L",\"CanLock\":" << (s.capable ? L"true" : L"false")
        << L",\"Gaming\":" << (s.game ? L"true" : L"false")
        << L",\"Camera\":" << (s.camera ? L"true" : L"false")
        << L",\"Synthetic\":" << (s.synthetic ? L"true" : L"false")
        << L",\"SampleReady\":" << (s.sampleReady ? L"true" : L"false")
        << L",\"Seat\":";
    bounds(out, s.settings.seat);
    out << L",\"Values\":[";
    std::array<uint32_t, wordCount> settings{};
    std::memcpy(settings.data(), &s.settings, wordCount * sizeof(uint32_t));
    for (auto item : settings) out << item << L',';
    out << s.settings.activeChallenge << L"],\"Metrics\":["
        << s.performance.cpu << L',' << s.performance.ram << L',' << s.performance.fps << L','
        << s.performance.authentication << L',' << s.performance.latency << L',' << s.performance.bodyMs
        << L',' << s.performance.trackMs << L"],\"People\":[";
    for (size_t i = 0; i < (std::min)(size_t(s.personCount), s.people.size()); ++i) {
        const auto& person = s.people[i];
        if (i) out << L',';
        out << L"{\"Id\":" << person.id << L",\"Detection\":" << person.detection
            << L",\"Continuity\":" << person.continuity << L",\"Bounds\":";
        bounds(out, person.bounds);
        out << L'}';
    }
    out << L"],\"Faces\":[";
    for (size_t i = 0; i < (std::min)(size_t(s.faceCount), s.faces.size()); ++i) {
        if (i) out << L',';
        bounds(out, s.faces[i]);
    }
    out << L"],\"Devices\":[";
    for (size_t i = 0; i < (std::min)(size_t(s.deviceCount), s.devices.size()); ++i) {
        if (i) out << L',';
        out << L"{\"Name\":"; string(out, s.devices[i].name);
        out << L",\"Id\":"; string(out, s.devices[i].id); out << L'}';
    }
    out << L"],\"History\":[";
    for (size_t i = 0; i < (std::min)(size_t(s.historyCount), s.history.size()); ++i) {
        if (i) out << L',';
        string(out, s.history[i].text);
    }
    out << L"]}";
    return out.str();
}
}

extern "C" __declspec(dllexport) HWND WINAPI PresenceBind(HWND window) {
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = DefWindowProcW;
    cls.lpszClassName = settingsClass;
    RegisterClassW(&cls);
    const HWND broker = CreateWindowExW(WS_EX_TOOLWINDOW, settingsClass, L"PresenceOS settings broker",
        WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, cls.hInstance, nullptr);
    if (broker) SetPropW(broker, L"PresenceOS.MainWindow", window);
    return broker;
}
extern "C" __declspec(dllexport) UINT WINAPI PresenceRead(
    wchar_t* output, UINT capacity, uint32_t* bitmap, UINT bitmapCapacity, UINT* width, UINT* height) {
    try {
        if (!output || !capacity || !width || !height || !FindWindowW(engineClass, nullptr)) return 0;
        thread_local SharedChannel channel;
        thread_local Preview preview;
        Status state;
        if (!channel.open(false) || !channel.read(state, bitmap ? &preview : nullptr)) return 0;
        auto json = snapshot(state);
        if (json.size() + 1 > capacity) return 0;
        std::wmemcpy(output, json.c_str(), json.size() + 1);
        *width = *height = 0;
        const size_t pixels = size_t(preview.width) * preview.height;
        if (bitmap && pixels && pixels <= bitmapCapacity && pixels <= preview.pixels.size()) {
            std::memcpy(bitmap, preview.pixels.data(), pixels * sizeof(uint32_t));
            *width = preview.width;
            *height = preview.height;
        }
        return static_cast<UINT>(json.size());
    } catch (...) { return 0; }
}
extern "C" __declspec(dllexport) BOOL WINAPI PresenceCommand(HWND window, UINT action) {
    return action <= static_cast<UINT>(Action::Exit) && sendCommand(window, static_cast<Action>(action));
}
extern "C" __declspec(dllexport) BOOL WINAPI PresenceApply(
    HWND window, const uint32_t* values, UINT count, const wchar_t* camera, const float* seat) {
    if (!values || count != wordCount + 1 || !seat || !camera) return FALSE;
    Settings settings;
    std::memcpy(&settings, values, wordCount * sizeof(uint32_t));
    settings.activeChallenge = values[wordCount];
    copyText(settings.cameraId, camera);
    settings.seat = {seat[0], seat[1], seat[2], seat[3]};
    return sendCommand(window, Action::Apply, &settings);
}
