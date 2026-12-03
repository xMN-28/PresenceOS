#include "engine/worker.hpp"
#include <stdexcept>

namespace presence {
Worker::Worker(HWND host) : host_(host) {
    if (!changed_ || !cancel_) throw std::runtime_error("Cannot create camera worker events.");
    thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
}
Worker::~Worker() {
    thread_.request_stop();
    SetEvent(cancel_.get());
    SetEvent(changed_.get());
}
void Worker::set(Work work, bool interrupt) {
    std::lock_guard lock(mutex_);
    work_ = std::move(work);
    if (interrupt) SetEvent(cancel_.get());
    SetEvent(changed_.get());
}
std::optional<Result> Worker::take() {
    std::lock_guard lock(mutex_);
    return std::exchange(latest_, std::nullopt);
}
void Worker::deliver(Result result) {
    std::lock_guard lock(mutex_);
    if (result.generation != work_.generation) return;
    const bool notify = !latest_;
    if (latest_ && latest_->generation == result.generation && latest_->enumerated && !result.enumerated) {
        result.devices = std::move(latest_->devices);
        result.enumerated = true;
    }
    latest_ = std::move(result);
    if (notify) PostMessageW(host_, observationMessage, 0, 0);
}

void Worker::run(std::stop_token stop) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::unique_ptr<Camera> camera;
    std::unique_ptr<Vision> vision;
    uint64_t generation = 0, enumerated = 0;
    State previousState = State::Initializing;
    bool opened = false;
    cv::Mat syntheticFrame;
    Time next{}, lastFrame{}, lastPreview{};
    double averageMs = 0, fps = 0;
    while (!stop.stop_requested()) {
        Work work;
        {
            std::lock_guard lock(mutex_);
            work = work_;
            if (!stop.stop_requested()) ResetEvent(cancel_.get());
        }
        if (stop.stop_requested()) break;
        if (generation != work.generation) {
            if (camera && opened) camera->close();
            if (vision) vision->invalidateTrack();
            opened = false;
            generation = work.generation;
            next = lastFrame = lastPreview = {};
            fps = averageMs = 0;
            previousState = State::Initializing;
        }
        Result result;
        result.generation = generation;
        try {
            if (work.enumerate && enumerated != generation) {
                if (!work.synthetic) {
                    if (!camera) camera = std::make_unique<Camera>();
                    result.devices = camera->devices();
                }
                result.enumerated = true;
                enumerated = generation;
            }
            if (!work.demand.camera) {
                if (opened) camera->close();
                opened = false;
                vision.reset();
                if (result.enumerated) deliver(std::move(result));
                WaitForSingleObject(changed_.get(), INFINITE);
                continue;
            }
            if (!work.synthetic && !camera) camera = std::make_unique<Camera>();
            if (!opened && !work.synthetic) {
                result.cameraIssue = camera->open(work.settings);
                if (result.cameraIssue != CameraIssue::None) {
                    result.detail = cameraIssueText(result.cameraIssue, camera->result());
                    deliver(std::move(result));
                    WaitForSingleObject(changed_.get(), INFINITE);
                    continue;
                }
                opened = true;
            }
            if (!vision) vision = std::make_unique<Vision>(executableDirectory() / L"models");
            const auto now = Clock::now();
            if (now < next) {
                if (result.enumerated) deliver(std::move(result));
                const auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(next - now);
                WaitForSingleObject(changed_.get(), static_cast<DWORD>(milliseconds.count()));
                continue;
            }
            cv::Mat frame;
            if (work.synthetic) {
                if (syntheticFrame.empty()) {
                    syntheticFrame = cv::Mat(480, 640, CV_8UC3, cv::Scalar(82, 57, 43));
                    syntheticFrame(cv::Rect(110, 85, 420, 285)).setTo(cv::Scalar(116, 90, 68));
                }
                frame = syntheticFrame;
            } else result.cameraIssue = camera->read(frame, cancel_.get());
            if (result.cameraIssue != CameraIssue::None) {
                result.detail = cameraIssueText(result.cameraIssue, camera->result());
                camera->close();
                opened = false;
                deliver(std::move(result));
                WaitForSingleObject(changed_.get(), INFINITE);
                continue;
            }
            if (frame.empty()) continue;
            const auto start = Clock::now();
            result.frame = result.cameraOpen = true;
            result.at = start;
            if (work.state == State::Trusted && previousState != State::Trusted)
                vision->authenticate(work.trustedTrack);
            result.observation = vision->inspect(frame, work.settings, work.state, work.demand,
                work.templates ? std::span<const float>(*work.templates) : std::span<const float>{}, start,
                work.trustedTrack);
            previousState = work.state;
            result.latency = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            if (work.preview && start - lastPreview >= 165ms) {
                result.preview = std::make_shared<Preview>();
                vision->preview(frame, work.settings.mirror != 0, *result.preview);
                lastPreview = start;
            }
            if (lastFrame != Time{}) {
                const double actual = 1.0 / std::chrono::duration<double>(start - lastFrame).count();
                fps = fps > 0 ? fps * .8 + actual * .2 : actual;
            }
            result.fps = fps;
            lastFrame = start;
            averageMs = averageMs > 0 ? averageMs * .82 + result.latency * .18 : result.latency;
            const double targetMs = 1000. / std::max(1u, work.demand.fps);
            const double interval = std::max(targetMs, averageMs * (work.state == State::Trusted ? 3.0 : 1.35));
            next = start + std::chrono::milliseconds(static_cast<long long>(interval));
            deliver(std::move(result));
        } catch (const std::exception& error) {
            if (camera) camera->close();
            vision.reset();
            opened = false;
            const std::string_view message(error.what());
            result.detail.assign(message.begin(), message.end());
            result.fatal = true;
            deliver(std::move(result));
            WaitForSingleObject(changed_.get(), INFINITE);
        }
    }
}
}
