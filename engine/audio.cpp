#include "engine/audio.hpp"
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <cstring>

namespace presence {
using Microsoft::WRL::ComPtr;
namespace {
constexpr size_t maxEndpoints = 16;
struct Entry { wchar_t id[258]{}; };
struct Journal { uint32_t version = 1, count = 0; std::array<Entry, maxEndpoints> endpoints{}; };
fs::path journalPath() { return dataDirectory() / L"audio-restore.dpapi"; }
bool writeJournal(const Journal& journal) {
    if (!journal.count) {
        std::error_code error;
        fs::remove(journalPath(), error);
        return !error;
    }
    return writeProtected(journalPath(), {reinterpret_cast<const uint8_t*>(&journal), sizeof(journal)});
}
Journal readJournal() {
    Journal journal;
    const auto bytes = readProtected(journalPath(), sizeof(journal));
    if (bytes.size() != sizeof(journal)) return journal;
    std::memcpy(&journal, bytes.data(), sizeof(journal));
    if (journal.version != 1 || journal.count > maxEndpoints) return {};
    for (size_t i = 0; i < journal.count; ++i)
        if (!wmemchr(journal.endpoints[i].id, 0, std::size(Entry{}.id))) return {};
    return journal;
}
ComPtr<IMMDeviceEnumerator> enumerator() {
    ComPtr<IMMDeviceEnumerator> result;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&result));
    return result;
}
ComPtr<IAudioEndpointVolume> volume(IMMDevice* device) {
    ComPtr<IAudioEndpointVolume> result;
    if (device) device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, nullptr,
                                 reinterpret_cast<void**>(result.GetAddressOf()));
    return result;
}
class JournalLock {
public:
    JournalLock() : mutex_(CreateMutexW(nullptr, FALSE, localObjectName(L"audio-journal").c_str())) {
        if (mutex_) {
            const auto result = WaitForSingleObject(mutex_.get(), 1000);
            locked_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
        }
    }
    ~JournalLock() { if (locked_) ReleaseMutex(mutex_.get()); }
    explicit operator bool() const { return locked_; }
private:
    Handle mutex_;
    bool locked_ = false;
};
bool restoreLocked() {
    auto journal = readJournal();
    if (!journal.count) return true;
    auto devices = enumerator();
    if (!devices) return false;
    Journal retry;
    for (size_t i = 0; i < journal.count; ++i) {
        ComPtr<IMMDevice> device;
        devices->GetDevice(journal.endpoints[i].id, &device);
        auto endpoint = volume(device.Get());
        if (!endpoint || FAILED(endpoint->SetMute(FALSE, nullptr)))
            retry.endpoints[retry.count++] = journal.endpoints[i];
    }
    return writeJournal(retry) && !retry.count;
}
uint64_t fileTime(FILETIME value) {
    return (uint64_t(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}
}
bool restoreAudioJournal() {
    JournalLock lock;
    return lock && restoreLocked();
}
struct AudioLease::Impl {
    Handle guardDone;
    bool active = false;
    unsigned lease = 0;
};
AudioLease::AudioLease() : impl_(std::make_unique<Impl>()) {}
AudioLease::~AudioLease() { release(); }
bool AudioLease::acquire() {
    if (impl_->active) return true;
    FILETIME created{}, ended{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user)) return false;
    const auto pid = std::to_wstring(GetCurrentProcessId());
    const auto generation = std::to_wstring(fileTime(created));
    const auto lease = std::to_wstring(++impl_->lease);
    const auto name = localObjectName(L"audio-done-" + pid + L"-" + generation + L"-" + lease);
    impl_->guardDone.reset(CreateEventW(nullptr, TRUE, FALSE, name.c_str()));
    if (!impl_->guardDone ||
        !launch(executableDirectory() / L"PresenceOSRecovery.exe", pid + L" " + generation + L" " + lease)) return false;
    impl_->active = true;
    return refresh();
}
bool AudioLease::refresh() {
    if (!impl_->active) return false;
    JournalLock lock;
    if (!lock) return false;
    auto devices = enumerator();
    if (!devices) return false;
    ComPtr<IMMDevice> device;
    if (devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &device) == E_NOTFOUND) return true;
    if (!device) return false;
    auto endpoint = volume(device.Get());
    BOOL muted = FALSE;
    if (!endpoint || FAILED(endpoint->GetMute(&muted))) return false;
    if (muted) return true;
    LPWSTR rawId = nullptr;
    if (FAILED(device->GetId(&rawId))) return false;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> id(rawId, CoTaskMemFree);
    auto journal = readJournal();
    for (size_t i = 0; i < journal.count; ++i)
        if (wcscmp(journal.endpoints[i].id, id.get()) == 0)
            return SUCCEEDED(endpoint->SetMute(TRUE, nullptr));
    if (journal.count == maxEndpoints || wcslen(id.get()) >= std::size(Entry{}.id)) return false;
    copyText(journal.endpoints[journal.count++].id, id.get());
    if (!writeJournal(journal)) return false;
    return SUCCEEDED(endpoint->SetMute(TRUE, nullptr));
}
void AudioLease::release() {
    if (!impl_->active) return;
    impl_->active = false;
    restoreAudioJournal();
    if (impl_->guardDone) SetEvent(impl_->guardDone.get());
    impl_->guardDone.reset();
}
}
