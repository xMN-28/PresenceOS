#pragma once

#include "engine/camera.hpp"
#include "engine/vision.hpp"
#include <mutex>
#include <thread>

namespace presence {
inline constexpr UINT observationMessage = WM_APP + 2;

struct Work {
    uint64_t generation{};
    State state{};
    Demand demand{};
    Settings settings;
    std::shared_ptr<const std::vector<float>> templates;
    bool preview = false, enumerate = false;
    TrackId trustedTrack = 0;
    bool synthetic = false;
};
struct Result {
    uint64_t generation{};
    Time at{};
    CameraIssue cameraIssue = CameraIssue::None;
    bool fatal = false, cameraOpen = false, frame = false, enumerated = false;
    Observation observation;
    std::shared_ptr<Preview> preview;
    std::vector<CameraDevice> devices;
    std::wstring detail;
    double latency = 0, fps = 0;
};

class Worker {
public:
    explicit Worker(HWND host);
    ~Worker();
    void set(Work work, bool interrupt);
    std::optional<Result> take();
private:
    void run(std::stop_token stop);
    void deliver(Result result);
    HWND host_;
    Handle changed_{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    Handle cancel_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::mutex mutex_;
    Work work_;
    std::optional<Result> latest_;
    std::jthread thread_;
};
}
