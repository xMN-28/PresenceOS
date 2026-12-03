#include "engine/protection.hpp"
#include "engine/worker.hpp"
#include <psapi.h>
#include <shellapi.h>
#include <wtsapi32.h>
#include <devguid.h>
#include <dbt.h>
#include <objbase.h>
#include <cstring>
#include <numeric>
#include <stdexcept>

namespace presence {
namespace {
constexpr UINT heartbeat = 1, deadlineTimer = 2, trayMessage = WM_APP + 1;
constexpr UINT trayOpen = 100, trayPause = 101, trayLock = 102, trayGame = 103,
               traySettings = 104, trayExit = 105, trayRetry = 106;
constexpr UINT trayResource = 101;

uint64_t ticks(FILETIME time) { return (uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime; }
const fs::path& statePath() {
    static const auto path = dataDirectory();
    return path;
}
std::shared_ptr<const std::vector<float>> biometricMemory(std::vector<float> value) {
    return std::shared_ptr<const std::vector<float>>(new std::vector<float>(std::move(value)),
        [](const std::vector<float>* original) {
            auto* data = const_cast<std::vector<float>*>(original);
            if (!data->empty()) SecureZeroMemory(data->data(), data->size() * sizeof(float));
            delete data;
        });
}
bool windowsSessionLocked() {
    LPWSTR buffer = nullptr;
    DWORD size = 0;
    bool locked = false;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION,
                                    WTSSessionInfoEx, &buffer, &size)) {
        if (size >= sizeof(WTSINFOEXW)) {
            const auto& info = *reinterpret_cast<const WTSINFOEXW*>(buffer);
            locked = info.Level == 1 &&
                (info.Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK ||
                 info.Data.WTSInfoExLevel1.SessionState == WTSDisconnected);
        }
        WTSFreeMemory(buffer);
    }
    return locked;
}
}

class Engine {
public:
    Engine(HWND hwnd, bool diagnostic, bool synthetic) : hw_(hwnd), diagnostic_(diagnostic), synthetic_(synthetic),
        protection_(hwnd), worker_(hwnd) {
        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
        if (!channel_.open(true)) throw std::runtime_error("Cannot open local status channel.");
        bool settingsBad = false, templatesBad = false;
        settings_ = diagnostic ? Settings{} : loadSettings(settingsBad);
        if (diagnostic) {
            settings_.startup = 0;
            settings_.history = 0;
        }
        templates_ = biometricMemory(diagnostic ? std::vector<float>{} : loadTemplates(templatesBad));
        const bool paused = settingsBad || (!diagnostic && !readProtected(statePath() / L"paused.dpapi", 1).empty());
        session_.start(!templates_->empty(), paused || !settings_.automatic);
        if (!synthetic && windowsSessionLocked()) session_.nativeLock(true);
        if (!diagnostic && settings_.history) loadHistory();
        if (!diagnostic) restoreAudioJournal();
        if (!diagnostic && !settingsBad && !setStartup(settings_.startup != 0))
            headline(L"Windows startup registration could not be changed.");
        if (settingsBad) headline(L"Settings could not be read. Review settings before resuming.");
        if (templatesBad) headline(L"Stored face samples could not be read. Enroll again.");
        tray_.cbSize = sizeof(tray_);
        tray_.hWnd = hw_;
        tray_.uID = 1;
        tray_.uCallbackMessage = trayMessage;
        tray_.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(trayResource));
        refreshTray(true);
        if (!synthetic) WTSRegisterSessionNotification(hw_, NOTIFY_FOR_THIS_SESSION);
        DEV_BROADCAST_DEVICEINTERFACE_W filter{};
        filter.dbcc_size = sizeof(filter);
        filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        filter.dbcc_classguid = {0xe5323777, 0xf976, 0x4f5b, {0x9b, 0x55, 0xb9, 0x46, 0x99, 0xc4, 0x6e, 0x44}};
        if (!synthetic) deviceNotification_ = RegisterDeviceNotificationW(hw_, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
        SetTimer(hw_, heartbeat, 1000, nullptr);
        enumerate_ = true;
        schedule(true);
        publish();
    }
    ~Engine() {
        protection_.leave();
        if (deviceNotification_) UnregisterDeviceNotification(deviceNotification_);
        WTSUnRegisterSessionNotification(hw_);
        Shell_NotifyIconW(NIM_DELETE, &tray_);
    }
    bool startHidden() const { return settings_.startHidden != 0; }

    LRESULT message(UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == taskbarCreated_) {
            refreshTray(true);
            return 0;
        }
        switch (message) {
        case WM_COPYDATA: {
            if (!sameUserAndSession(reinterpret_cast<HWND>(wParam))) return 0;
            const auto& data = *reinterpret_cast<const COPYDATASTRUCT*>(lParam);
            if (data.dwData != commandTag || data.cbData != sizeof(Command) || !data.lpData) return 0;
            const auto& command = *static_cast<const Command*>(data.lpData);
            return run(command.action, &command.settings);
        }
        case observationMessage: receive(); return 0;
        case emergencyMessage:
            if (secured(session_.state()) && protection_.active()) {
                const auto before = session_.state();
                log(L"Emergency recovery activated");
                pause(true);
                headline(L"Protection remains paused until you resume it.");
                changed(before, true);
            }
            return 0;
        case WM_TIMER:
            if (wParam == heartbeat) tick();
            if (wParam == deadlineTimer) {
                const auto before = session_.state();
                session_.tick(Clock::now(), std::chrono::milliseconds(settings_.absenceMs));
                changed(before);
            }
            return 0;
        case WM_DISPLAYCHANGE:
            if (!protection_.topologyChanged()) failProtected(L"Windows could not cover the changed displays.");
            return 0;
        case WM_DEVICECHANGE:
            if (wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE) {
                enumerate_ = true;
                if (session_.state() == State::CameraUnavailable && wParam == DBT_DEVICEARRIVAL)
                    run(Action::Retry);
            }
            return 0;
        case WM_WTSSESSION_CHANGE:
            if (wParam == WTS_SESSION_LOCK || wParam == WTS_SESSION_UNLOCK ||
                wParam == WTS_REMOTE_CONNECT || wParam == WTS_REMOTE_DISCONNECT ||
                wParam == WTS_CONSOLE_CONNECT || wParam == WTS_CONSOLE_DISCONNECT) {
                const auto before = session_.state();
                session_.nativeLock(wParam == WTS_SESSION_LOCK || wParam == WTS_REMOTE_DISCONNECT ||
                    wParam == WTS_CONSOLE_DISCONNECT || (wParam != WTS_SESSION_UNLOCK && windowsSessionLocked()));
                clearEnrollment();
                headline(L"");
                changed(before, true);
            }
            return 0;
        case WM_POWERBROADCAST:
            if (wParam == PBT_APMSUSPEND || wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
                const auto before = session_.state();
                session_.suspend(wParam == PBT_APMSUSPEND);
                clearEnrollment();
                changed(before, true);
            }
            return TRUE;
        case trayMessage: {
            const UINT event = LOWORD(lParam);
            if (event == WM_CONTEXTMENU || event == WM_RBUTTONUP) trayMenu();
            if (event == NIN_SELECT || event == NIN_KEYSELECT || event == WM_LBUTTONDBLCLK) run(Action::Open);
            return 0;
        }
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION:
            if (wParam) {
                protection_.leave();
                session_.suspend(true);
                schedule(true);
                PostQuitMessage(0);
            }
            return 0;
        case WM_CLOSE: PostQuitMessage(0); return 0;
        default: return DefWindowProcW(hw_, message, wParam, lParam);
        }
    }

    bool run(Action action, const Settings* requested = nullptr) {
        const auto before = session_.state();
        const bool privacy = secured(before) || before == State::WindowsLocked || before == State::Suspended;
        if (privacy && action != Action::Exit && action != Action::PreviewOff) return false;
        bool reset = false;
        switch (action) {
        case Action::Open: return openSettings();
        case Action::Pause:
            pause(false);
            reset = true;
            break;
        case Action::Resume:
            if (!settings_.automatic) {
                auto enabled = settings_;
                enabled.automatic = 1;
                if (!saveSettingsIfAllowed(enabled)) return false;
                settings_ = enabled;
            }
            session_.resume();
            persistPause();
            retryAt_ = {};
            headline(L"");
            reset = true;
            break;
        case Action::Lock:
            if (!status_.camera || templates_->empty()) return false;
            session_.lock();
            break;
        case Action::Retry:
            session_.retry();
            retryAt_ = {};
            enumerate_ = true;
            headline(L"");
            reset = true;
            break;
        case Action::ToggleGame: {
            auto changed = settings_;
            changed.gameMode = !changed.gameMode;
            if (!saveSettingsIfAllowed(changed)) return false;
            settings_ = changed;
            break;
        }
        case Action::Enroll:
            if (session_.paused()) return false;
            clearEnrollment();
            session_.enroll();
            headline(L"Look directly at the camera, then capture the first sample.");
            reset = true;
            break;
        case Action::Sample:
            if (before != State::Enrolling || !sample_ || Clock::now() - sampleTime_ > 1300ms) return false;
            if (!samples_.empty()) {
                const float score = std::inner_product(sample_->begin(), sample_->end(), samples_.begin(), 0.f);
                if (score < .34f) {
                    headline(L"This view differs from the first sample. Turn slightly toward the camera.");
                    publish();
                    return false;
                }
            }
            samples_.insert(samples_.end(), sample_->begin(), sample_->end());
            sample_.reset();
            status_.sampleReady = 0;
            if (samples_.size() == sampleCount * templateDimensions) {
                if (diagnostic_ || !saveTemplates(samples_)) {
                    samples_.resize((sampleCount - 1) * templateDimensions);
                    headline(L"Face samples could not be saved. Check the current Windows profile.");
                    publish();
                    return false;
                }
                templates_ = biometricMemory(std::move(samples_));
                session_.enrollmentSaved();
                log(L"Face enrollment saved");
                headline(L"Face enrollment complete.");
                reset = true;
            }
            break;
        case Action::CancelEnroll:
            if (before == State::Enrolling) {
                clearEnrollment();
                session_.retry();
                reset = true;
            }
            break;
        case Action::Delete: {
            if (diagnostic_) return false;
            std::error_code error;
            fs::remove(statePath() / L"face.dpapi", error);
            if (error) return false;
            templates_ = biometricMemory({});
            clearEnrollment();
            session_.enrollmentDeleted();
            headline(L"Face enrollment deleted.");
            log(L"Face enrollment deleted");
            reset = true;
            break;
        }
        case Action::Test:
            if (templates_->empty() || session_.paused()) return false;
            session_.retry();
            headline(L"Sit in the region and look toward the camera.");
            reset = true;
            break;
        case Action::Apply:
            if (!requested || !apply(*requested)) return false;
            reset = true;
            break;
        case Action::PreviewOn: {
            const HWND ui = settingsWindow();
            if (!ui || !sameUserAndSession(ui) || !IsWindowVisible(ui) || IsIconic(ui)) return false;
            const bool first = previewUntil_ == Time{};
            previewUntil_ = Clock::now() + 2200ms;
            if (first) enumerate_ = true;
            if (!first) return true;
            reset = before == State::Unenrolled || before == State::Paused ||
                    before == State::CameraUnavailable || before == State::Error;
            break;
        }
        case Action::PreviewOff:
            previewUntil_ = {};
            status_.hasPreview = 0;
            if (before == State::Enrolling) {
                clearEnrollment();
                session_.retry();
                reset = true;
            }
            break;
        case Action::ClearHistory: {
            std::error_code error;
            if (!diagnostic_) fs::remove(statePath() / L"history.log", error);
            if (error) return false;
            status_.historyCount = 0;
            status_.history = {};
            break;
        }
        case Action::Exit:
            protection_.leave();
            if (const HWND ui = settingsWindow()) PostMessageW(ui, WM_CLOSE, 0, 0);
            PostQuitMessage(0);
            return true;
        default: return false;
        }
        changed(before, reset);
        return true;
    }

private:
    bool saveSettingsIfAllowed(const Settings& settings) { return diagnostic_ || saveSettings(settings); }
    void headline(std::wstring_view text) { copyText(status_.detail, text); }
    bool apply(const Settings& requested) {
        if (!valid(requested)) return false;
        if (!diagnostic_ && requested.startup != settings_.startup && !setStartup(requested.startup != 0))
            return false;
        if (!saveSettingsIfAllowed(requested)) {
            if (!diagnostic_) setStartup(settings_.startup != 0);
            return false;
        }
        const bool changedAutomatic = requested.automatic != settings_.automatic;
        const bool orientationChanged = requested.rotation != settings_.rotation ||
                                        wcscmp(requested.cameraId, settings_.cameraId) != 0;
        settings_ = requested;
        if (orientationChanged) headline(L"Check the seating area against the new camera view.");
        clearEnrollment();
        if (!settings_.automatic) session_.pause();
        else if (changedAutomatic) session_.resume();
        else session_.retry();
        persistPause();
        enumerate_ = true;
        return true;
    }
    void persistPause() {
        if (diagnostic_) return;
        bool ok = true;
        if (session_.paused()) {
            constexpr uint8_t paused[]{1};
            ok = writeProtected(statePath() / L"paused.dpapi", paused);
        } else {
            std::error_code error;
            fs::remove(statePath() / L"paused.dpapi", error);
            ok = !error;
        }
        if (!ok) headline(L"Windows could not save the pause preference.");
    }
    void clearEnrollment() {
        if (!samples_.empty()) SecureZeroMemory(samples_.data(), samples_.size() * sizeof(float));
        samples_.clear();
        if (sample_) SecureZeroMemory(sample_->data(), sizeof(Embedding));
        sample_.reset();
        status_.sampleReady = 0;
    }
    void pause(bool emergency) {
        clearEnrollment();
        session_.pause();
        persistPause();
        status_.hasPreview = 0;
        if (!emergency) headline(L"Camera and recognition are off.");
    }
    bool openSettings() {
        HWND existing = settingsWindow();
        if (existing && sameUserAndSession(existing)) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
            return true;
        }
        AllowSetForegroundWindow(ASFW_ANY);
        return launch(executableDirectory() / L"fluent" / L"PresenceOSSettings.exe");
    }
    void schedule(bool reset) {
        const bool preview = previewUntil_ != Time{} && !secured(session_.state());
        const auto demand = session_.demand(preview, gaming_, settings_.normalFps, settings_.gameFps,
                                            settings_.authFps);
        reset = reset || (cameraDemand_ && !demand.camera);
        cameraDemand_ = demand.camera;
        if (reset) {
            ++generation_;
            status_.camera = 0;
            status_.hasPreview = 0;
            status_.face = status_.person = {};
            status_.confidence = 0;
            status_.similarity = -2;
            status_.personCount = status_.faceCount = status_.modelFlags = 0;
            status_.liveness = Liveness::Unavailable;
            status_.liveScore = -1;
            status_.performance.fps = status_.performance.latency = 0;
        }
        if (!demand.camera) {
            status_.camera = 0;
            status_.hasPreview = 0;
            status_.performance.fps = status_.performance.latency = 0;
        }
        worker_.set({generation_, session_.state(), demand, settings_, templates_, preview, enumerate_,
                     session_.trustedTrack(), synthetic_}, reset);
    }
    void publish(const Preview* image = nullptr) {
        status_.state = session_.state();
        status_.synthetic = synthetic_;
        status_.trustedTrack = session_.trustedTrack();
        status_.reason = session_.reason();
        status_.enrolled = !templates_->empty();
        status_.paused = session_.paused();
        status_.game = gaming_;
        status_.capable = status_.camera && status_.enrolled && !status_.paused &&
                          session_.state() != State::Enrolling &&
                          session_.state() != State::Error && session_.state() != State::CameraUnavailable;
        status_.enrollmentStep = static_cast<uint32_t>(samples_.size() / templateDimensions);
        status_.settings = settings_;
        channel_.publish(status_, image);
    }
    void changed(State previous, bool reset = false) {
        State now = session_.state();
        if (!secured(previous) && secured(now)) {
            previewUntil_ = {};
            status_.hasPreview = 0;
            if (diagnostic_ || !protection_.enter(settings_)) {
                failProtected(L"Privacy surfaces or input protection could not start.");
                return;
            }
            if (!protection_.audioOk()) headline(L"Privacy is active. The audio endpoint could not be muted.");
            lockedAt_ = Clock::now();
            log(L"Soft lock: " + std::wstring(reasonLabel(session_.reason())));
        } else if (now == State::Restoring) {
            protection_.leave();
            session_.restored();
            now = session_.state();
            log(L"Desktop restored");
        } else if (secured(previous) && !secured(now)) protection_.leave();
        if (now != previous) {
            if (now == State::Uncertain) {
                SetTimer(hw_, deadlineTimer, 40, nullptr);
                log(reasonLabel(session_.reason()));
            } else KillTimer(hw_, deadlineTimer);
            if (now == State::Authenticating || now == State::SecuredAuthenticating) authStart_ = {};
            if (now == State::Trusted && authStart_ != Time{}) {
                status_.performance.authentication =
                    std::chrono::duration<double, std::milli>(Clock::now() - authStart_).count();
                headline(L"Face authentication succeeded.");
                log(L"Face authenticated");
            } else if (now == State::Trusted && session_.reason() == Reason::Recovered) {
                headline(reasonLabel(Reason::Recovered));
                log(reasonLabel(Reason::Recovered));
            }
            if (now == State::Paused) log(L"Protection paused");
            if (previous == State::Paused && now == State::Authenticating) log(L"Protection resumed");
            if (now == State::WindowsLocked) log(L"Windows session locked");
            refreshTray(false);
        }
        schedule(reset);
        publish();
    }
    void failProtected(std::wstring_view reason) {
        const auto before = session_.state();
        bool requested = false;
        if (!diagnostic_ && before != State::WindowsLocked) requested = LockWorkStation() != FALSE;
        protection_.leave();
        session_.failure();
        std::wstring detail(reason);
        detail += requested ? L" Windows lock requested." : L" Protection is suspended.";
        headline(detail);
        log(L"Protection fail-safe: " + std::wstring(reason));
        notify(detail);
        KillTimer(hw_, deadlineTimer);
        refreshTray(false);
        schedule(true);
        publish();
    }
    void receive() {
        auto result = worker_.take();
        if (!result || result->generation != generation_) return;
        const auto before = session_.state();
        if (result->enumerated) {
            status_.deviceCount = static_cast<uint32_t>(std::min(result->devices.size(), status_.devices.size()));
            std::copy_n(result->devices.begin(), status_.deviceCount, status_.devices.begin());
            enumerate_ = false;
        }
        if (result->fatal) {
            if (secured(before) || before == State::Trusted || before == State::Uncertain)
                failProtected(result->detail);
            else {
                session_.failure();
                headline(result->detail);
                notify(result->detail);
                changed(before, true);
            }
            return;
        }
        if (result->cameraIssue != CameraIssue::None) {
            const bool unresolved = result->cameraIssue != CameraIssue::Busy && result->cameraIssue != CameraIssue::Access;
            if (unresolved && (secured(before) || before == State::Trusted || before == State::Uncertain)) {
                failProtected(result->detail);
                return;
            }
            session_.cameraLost();
            retryAt_ = Clock::now() + std::chrono::seconds(retryDelay_);
            retryDelay_ = std::min(120u, retryDelay_ * 2);
            headline(result->detail);
            if (lastCameraNotice_ == Time{} || Clock::now() - lastCameraNotice_ > 120s) {
                log(L"Camera unavailable");
                notify(result->detail);
                lastCameraNotice_ = Clock::now();
            }
            changed(before, true);
            return;
        }
        if (result->frame) {
            retryDelay_ = 5;
            status_.camera = result->cameraOpen;
            status_.performance.latency = result->latency;
            status_.performance.fps = result->fps;
            status_.performance.bodyMs = result->observation.bodyMs;
            status_.performance.trackMs = result->observation.trackMs;
            status_.face = result->observation.face;
            status_.person = result->observation.person;
            status_.confidence = result->observation.confidence;
            status_.similarity = result->observation.similarity;
            status_.liveScore = result->observation.liveScore;
            status_.liveness = result->observation.liveness;
            status_.modelFlags = result->observation.modelFlags;
            status_.personCount = result->observation.personCount;
            status_.faceCount = result->observation.faceCount;
            status_.people = result->observation.people;
            status_.faces = result->observation.faces;
            if (secured(before)) protection_.prompt(result->observation.feedback);
            if (before == State::Enrolling) {
                sample_ = result->observation.embedding;
                sampleTime_ = result->at;
                status_.sampleReady = sample_.has_value();
            } else {
                const auto evidence = result->observation.evidence.kind;
                if (evidence == Evidence::Match && authStart_ == Time{} &&
                    (before == State::Authenticating || before == State::Uncertain || before == State::SecuredAuthenticating))
                    authStart_ = result->at;
                else if (evidence == Evidence::UnknownFace || evidence == Evidence::RejectedSpoof) {
                    authStart_ = {};
                    if (lastFailure_ == Time{} || Clock::now() - lastFailure_ > 15s) {
                        log(evidence == Evidence::RejectedSpoof ? L"Liveness rejected presentation" : L"Face authentication unsuccessful");
                        lastFailure_ = Clock::now();
                    }
                } else if (evidence != Evidence::Match && before != State::Trusted)
                    authStart_ = {};
                session_.observe(result->observation.evidence, result->at);
            }
            if (before == State::Enrolling || before == State::Authenticating ||
                before == State::SecuredAuthenticating || previewUntil_ != Time{})
                headline(result->observation.feedback);
            if (session_.state() == before) {
                if (result->preview && previewUntil_ != Time{}) status_.hasPreview = 1;
                publish(previewUntil_ != Time{} ? result->preview.get() : nullptr);
                return;
            }
        }
        changed(before);
    }
    void tick() {
        const auto now = Clock::now();
        const auto before = session_.state();
        if (previewUntil_ != Time{} && now >= previewUntil_) run(Action::PreviewOff);
        if (session_.state() == State::CameraUnavailable && retryAt_ != Time{} && now >= retryAt_) {
            run(Action::Retry);
            return;
        }
        if (protection_.active()) {
            protection_.maintain();
            if (settings_.nativeLockMinutes && now - lockedAt_ >= std::chrono::minutes(settings_.nativeLockMinutes)) {
                if (!diagnostic_ && LockWorkStation()) lockedAt_ = now;
            }
        }
        const bool game = settings_.gameMode || (settings_.autoGame &&
            fullscreenApplication(hw_, settingsWindow()));
        if (!secured(session_.state()) && game != gaming_) {
            gaming_ = game;
            schedule(false);
        }
        if (now - lastMeasure_ >= 2s) measure(now);
        if (before != session_.state()) refreshTray(false);
        publish();
    }
    void measure(Time now) {
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
            const auto total = ticks(kernel) + ticks(user);
            if (lastMeasure_ != Time{}) {
                const auto elapsed = std::chrono::duration<double>(now - lastMeasure_).count();
                const auto processors = std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
                status_.performance.cpu = double(total - lastCpu_) / (100000. * elapsed * processors);
                if (status_.cpuHistoryCount == performanceLimit) {
                    std::move(status_.cpuHistory.begin() + 1, status_.cpuHistory.end(), status_.cpuHistory.begin());
                    --status_.cpuHistoryCount;
                }
                status_.cpuHistory[status_.cpuHistoryCount++] = status_.performance.cpu;
            }
            lastCpu_ = total;
        }
        PROCESS_MEMORY_COUNTERS counters{sizeof(counters)};
        if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
            status_.performance.ram = double(counters.WorkingSetSize) / (1024 * 1024);
        lastMeasure_ = now;
    }
    void log(std::wstring_view event) {
        if (!settings_.history || diagnostic_) return;
        SYSTEMTIME time{};
        GetLocalTime(&time);
        wchar_t prefix[52]{};
        swprintf_s(prefix, L"%04u-%02u-%02u  %02u:%02u:%02u   ",
                   time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond);
        if (status_.historyCount == historyLimit) {
            std::move(status_.history.begin() + 1, status_.history.end(), status_.history.begin());
            --status_.historyCount;
        }
        copyText(status_.history[status_.historyCount++].text, std::wstring(prefix) + std::wstring(event));
        writeProtected(statePath() / L"history.log",
            {reinterpret_cast<const uint8_t*>(status_.history.data()),
             status_.historyCount * sizeof(HistoryEntry)});
    }
    void loadHistory() {
        const auto bytes = readProtected(statePath() / L"history.log", sizeof(status_.history));
        if (bytes.empty() || bytes.size() % sizeof(HistoryEntry) != 0) return;
        std::memcpy(status_.history.data(), bytes.data(), bytes.size());
        status_.historyCount = static_cast<uint32_t>(bytes.size() / sizeof(HistoryEntry));
        for (auto& entry : status_.history) entry.text[std::size(entry.text) - 1] = 0;
    }
    void refreshTray(bool add) {
        const auto state = session_.state();
        const PCWSTR standard = state == State::Error ? IDI_ERROR :
            state == State::CameraUnavailable ? IDI_WARNING :
            secured(state) ? IDI_SHIELD : state == State::Paused ? IDI_INFORMATION :
            state == State::Trusted ? MAKEINTRESOURCEW(trayResource) : IDI_APPLICATION;
        tray_.hIcon = LoadIconW(state == State::Trusted ? GetModuleHandleW(nullptr) : nullptr, standard);
        tray_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        copyText(tray_.szTip, L"PresenceOS " PRESENCEOS_VERSION L" · " + std::wstring(label(state)));
        if (Shell_NotifyIconW(add ? NIM_ADD : NIM_MODIFY, &tray_) && add) {
            tray_.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &tray_);
        }
    }
    void notify(std::wstring_view text) {
        if (diagnostic_) return;
        auto notification = tray_;
        notification.uFlags = NIF_INFO;
        notification.dwInfoFlags = NIIF_WARNING | NIIF_RESPECT_QUIET_TIME;
        copyText(notification.szInfoTitle, L"PresenceOS");
        copyText(notification.szInfo, text);
        Shell_NotifyIconW(NIM_MODIFY, &notification);
    }
    void trayMenu() {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, trayOpen, L"Open PresenceOS");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, trayPause, session_.paused() ? L"Resume protection" : L"Pause protection");
        AppendMenuW(menu, MF_STRING | (status_.capable ? MF_ENABLED : MF_GRAYED), trayLock, L"Soft lock now");
        AppendMenuW(menu, MF_STRING | (settings_.gameMode ? MF_CHECKED : MF_UNCHECKED), trayGame, L"Gaming mode");
        if (session_.state() == State::CameraUnavailable || session_.state() == State::Error)
            AppendMenuW(menu, MF_STRING, trayRetry, L"Retry camera");
        AppendMenuW(menu, MF_STRING, traySettings, L"Settings");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, trayExit, L"Exit PresenceOS");
        POINT screen{};
        GetCursorPos(&screen);
        SetForegroundWindow(hw_);
        switch (TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                               screen.x, screen.y, 0, hw_, nullptr)) {
        case trayOpen:
        case traySettings: run(Action::Open); break;
        case trayPause: run(session_.paused() ? Action::Resume : Action::Pause); break;
        case trayLock: run(Action::Lock); break;
        case trayGame: run(Action::ToggleGame); break;
        case trayRetry: run(Action::Retry); break;
        case trayExit: run(Action::Exit); break;
        }
        PostMessageW(hw_, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }

    HWND hw_;
    bool diagnostic_, synthetic_;
    SharedChannel channel_;
    Settings settings_;
    Status status_;
    Session session_;
    Protection protection_;
    Worker worker_;
    std::shared_ptr<const std::vector<float>> templates_;
    std::vector<float> samples_;
    std::optional<Embedding> sample_;
    HDEVNOTIFY deviceNotification_ = nullptr;
    NOTIFYICONDATAW tray_{};
    UINT taskbarCreated_ = 0;
    uint64_t generation_ = 0, lastCpu_ = 0;
    unsigned retryDelay_ = 5;
    bool gaming_ = false, enumerate_ = false, cameraDemand_ = false;
    Time previewUntil_{}, sampleTime_{}, authStart_{}, retryAt_{}, lockedAt_{}, lastMeasure_{},
         lastFailure_{}, lastCameraNotice_{};
};
LRESULT CALLBACK windowProcedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* engine = reinterpret_cast<Engine*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return engine ? engine->message(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int) {
    using namespace presence;
    const std::wstring_view command(arguments);
    const bool startup = command == L"--startup", synthetic = command == L"--diagnostic";
    const bool diagnostic = synthetic || command == L"--diagnostic-camera";
    try {
        WNDCLASSW cls{};
        cls.lpfnWndProc = windowProcedure;
        cls.lpszClassName = engineClass;
        cls.hInstance = instance;
        if (!RegisterClassW(&cls)) return 1;
        const bool stopping = command == L"--stop";
        Handle single(CreateMutexW(nullptr, FALSE, localObjectName(L"engine").c_str()));
        const bool existing = GetLastError() == ERROR_ALREADY_EXISTS;
        if (!single) return 1;
        if (existing || stopping) {
            HWND sender = CreateWindowExW(0, engineClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                           nullptr, instance, nullptr);
            if (sender && (!startup || stopping)) {
                for (unsigned attempt = 0; attempt < 12; ++attempt) {
                    HWND target = FindWindowW(engineClass, nullptr);
                    DWORD pid = 0;
                    if (target && stopping) GetWindowThreadProcessId(target, &pid);
                    Handle engineProcess(pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr);
                    if (sendCommand(sender, stopping ? Action::Exit : Action::Open)) {
                        if (engineProcess && WaitForSingleObject(engineProcess.get(), 6000) != WAIT_OBJECT_0) {
                            DestroyWindow(sender);
                            return 1;
                        }
                        break;
                    }
                    if (stopping && !FindWindowW(engineClass, nullptr)) break;
                    Sleep(100);
                }
                DestroyWindow(sender);
            }
            return 0;
        }
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(com)) return 1;
        struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
        HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, engineClass, L"PresenceOS engine", WS_POPUP,
                                      0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
        if (!window) return 1;
        {
            Engine engine(window, diagnostic, synthetic);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&engine));
            if (!startup || !engine.startHidden()) engine.run(Action::Open);
            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        }
        DestroyWindow(window);
        return 0;
    } catch (const std::exception&) {
        if (!startup) MessageBoxW(nullptr, L"PresenceOS could not initialize. Close other instances and reinstall if this continues.",
                                  L"PresenceOS", MB_OK | MB_ICONERROR);
        return 1;
    }
}
