#include "engine/camera.hpp"
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <opencv2/imgproc.hpp>
#include <atomic>
#include <cmath>
#include <mutex>
#include <stdexcept>

namespace presence {
using Microsoft::WRL::ComPtr;
namespace {
constexpr DWORD stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

struct Devices {
    IMFActivate** values = nullptr;
    UINT32 count = 0;
    HRESULT error = S_OK;
    Devices() {
        ComPtr<IMFAttributes> attributes;
        error = MFCreateAttributes(&attributes, 1);
        if (SUCCEEDED(error)) error = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                                                           MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        if (SUCCEEDED(error)) error = MFEnumDeviceSources(attributes.Get(), &values, &count);
    }
    ~Devices() {
        for (UINT32 i = 0; i < count; ++i) values[i]->Release();
        CoTaskMemFree(values);
    }
};
std::wstring attribute(IMFActivate* device, REFGUID key) {
    LPWSTR text = nullptr;
    if (FAILED(device->GetAllocatedString(key, &text, nullptr))) return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> memory(text, CoTaskMemFree);
    return text;
}

class Callback final : public IMFSourceReaderCallback {
public:
    Handle ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::mutex mutex;
    ComPtr<IMFSample> sample;
    HRESULT result = S_OK;
    DWORD flags = 0;
    STDMETHODIMP QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(IMFSourceReaderCallback)) return E_NOINTERFACE;
        *object = static_cast<IMFSourceReaderCallback*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++references_; }
    STDMETHODIMP_(ULONG) Release() override {
        const auto remaining = --references_;
        if (!remaining) delete this;
        return remaining;
    }
    STDMETHODIMP OnReadSample(HRESULT status, DWORD, DWORD sampleFlags, LONGLONG, IMFSample* value) override {
        {
            std::lock_guard lock(mutex);
            result = status;
            flags = sampleFlags;
            sample = value;
        }
        SetEvent(ready.get());
        return S_OK;
    }
    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }
    STDMETHODIMP OnFlush(DWORD) override { return S_OK; }
private:
    std::atomic<ULONG> references_{1};
};

CameraIssue classify(HRESULT result) {
    if (result == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) ||
        result == HRESULT_FROM_WIN32(ERROR_BUSY) ||
        result == MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED) return CameraIssue::Busy;
    if (result == MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED ||
        result == HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED) ||
        result == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) return CameraIssue::Missing;
    if (result == E_ACCESSDENIED) return CameraIssue::Access;
    return CameraIssue::Failure;
}
}

struct Camera::Impl {
    ComPtr<IMFActivate> device;
    ComPtr<IMFMediaSource> source;
    ComPtr<IMFSourceReader> reader;
    ComPtr<Callback> callback;
    cv::Mat bgr, transformed;
    Settings settings;
    UINT32 width = 0, height = 0;
    LONG stride = 0;
    HRESULT last = S_OK;
    bool com = false, mf = false;
    bool pending = false;
};

Camera::Camera() : impl_(std::make_unique<Impl>()) {
    impl_->com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    if (!impl_->com) throw std::runtime_error("Cannot initialize COM for camera capture.");
    impl_->mf = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    if (!impl_->mf) {
        CoUninitialize();
        throw std::runtime_error("Windows Media Foundation is unavailable.");
    }
}
Camera::~Camera() {
    close();
    if (impl_->mf) MFShutdown();
    if (impl_->com) CoUninitialize();
}
void Camera::close() {
    auto& c = *impl_;
    c.reader.Reset();
    if (c.source) c.source->Shutdown();
    if (c.device) c.device->ShutdownObject();
    c.source.Reset();
    c.device.Reset();
    c.callback.Reset();
    c.bgr.release();
    c.transformed.release();
    c.pending = false;
}
std::vector<CameraDevice> Camera::devices() {
    Devices list;
    std::vector<CameraDevice> result;
    for (UINT32 i = 0; i < list.count && result.size() < deviceLimit; ++i) {
        auto id = attribute(list.values[i], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK);
        if (id.empty() || id.size() >= std::size(CameraDevice{}.id)) continue;
        auto& entry = result.emplace_back();
        copyText(entry.id, id);
        copyText(entry.name, attribute(list.values[i], MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME));
    }
    return result;
}
CameraIssue Camera::open(const Settings& settings) {
    close();
    auto& c = *impl_;
    c.settings = settings;
    const auto failure = [&](HRESULT hr) { c.last = hr; close(); return classify(hr); };
    Devices cameras;
    if (FAILED(cameras.error)) return failure(cameras.error);
    for (UINT32 i = 0; i < cameras.count; ++i) {
        if (!settings.cameraId[0] ||
            attribute(cameras.values[i], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK) == settings.cameraId) {
            c.device = cameras.values[i];
            break;
        }
    }
    if (!c.device) return failure(HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
    HRESULT hr = c.device->ActivateObject(IID_PPV_ARGS(&c.source));
    if (FAILED(hr)) return failure(hr);
    ComPtr<IMFAttributes> attributes;
    c.callback.Attach(new Callback);
    if (!c.callback->ready) return failure(E_OUTOFMEMORY);
    if (FAILED(hr = MFCreateAttributes(&attributes, 3)) ||
        FAILED(hr = attributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, c.callback.Get())) ||
        FAILED(hr = attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) ||
        FAILED(hr = MFCreateSourceReaderFromMediaSource(c.source.Get(), attributes.Get(), &c.reader)))
        return failure(hr);
    c.reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    if (FAILED(hr = c.reader->SetStreamSelection(stream, TRUE))) return failure(hr);
    struct Format { ComPtr<IMFMediaType> type; double score; };
    std::vector<Format> formats;
    for (DWORD index = 0; index < 128; ++index) {
        ComPtr<IMFMediaType> type;
        if (FAILED(c.reader->GetNativeMediaType(stream, index, &type))) break;
        UINT32 w = 0, h = 0, rate = 0, divisor = 0;
        GUID subtype{};
        if (FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h)) || !w || !h ||
            w > 1920 || h > 1080 || FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype))) continue;
        MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &rate, &divisor);
        const double fps = divisor ? double(rate) / divisor : 0;
        const double sizeCost = std::abs(std::log(double(w) / settings.width)) +
                                std::abs(std::log(double(h) / settings.height));
        const double cost = sizeCost * 8 + (fps < 15 ? 8 : std::abs(fps - 20) / 20) +
                            (subtype == MFVideoFormat_YUY2 || subtype == MFVideoFormat_NV12 ? 0 : 1);
        formats.push_back({std::move(type), cost});
    }
    std::stable_sort(formats.begin(), formats.end(),
         [](const Format& a, const Format& b) { return a.score < b.score; });
    ComPtr<IMFMediaType> output;
    if (FAILED(hr = MFCreateMediaType(&output)) ||
        FAILED(hr = output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(hr = output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32))) return failure(hr);
    for (auto& format : formats) {
        if (FAILED(hr = c.reader->SetCurrentMediaType(stream, nullptr, format.type.Get())) ||
            FAILED(hr = c.reader->SetCurrentMediaType(stream, nullptr, output.Get()))) continue;
        ComPtr<IMFMediaType> actual;
        if (FAILED(hr = c.reader->GetCurrentMediaType(stream, &actual)) ||
            FAILED(hr = MFGetAttributeSize(actual.Get(), MF_MT_FRAME_SIZE, &c.width, &c.height))) continue;
        UINT32 packedStride = 0;
        if (SUCCEEDED(actual->GetUINT32(MF_MT_DEFAULT_STRIDE, &packedStride)))
            c.stride = static_cast<LONG>(packedStride);
        else if (FAILED(MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, c.width, &c.stride)))
            c.stride = static_cast<LONG>(c.width * 4);
        if (c.width && c.height && c.width <= 1920 && c.height <= 1080) {
            c.last = S_OK;
            return CameraIssue::None;
        }
    }
    return failure(FAILED(hr) ? hr : MF_E_INVALIDMEDIATYPE);
}

CameraIssue Camera::read(cv::Mat& frame, HANDLE cancel) {
    auto& c = *impl_;
    frame.release();
    if (!c.reader) return CameraIssue::Failure;
    const HANDLE events[] = {cancel, c.callback->ready.get()};
    const Time stopAt = Clock::now() + 2000ms;
    while (Clock::now() < stopAt) {
        if (!c.pending) {
            c.last = c.reader->ReadSample(stream, 0, nullptr, nullptr, nullptr, nullptr);
            if (FAILED(c.last)) return classify(c.last);
            c.pending = true;
        }
        const DWORD wait = WaitForMultipleObjects(2, events, FALSE, 100);
        if (wait == WAIT_OBJECT_0) return CameraIssue::None;
        if (wait == WAIT_TIMEOUT) continue;
        if (wait != WAIT_OBJECT_0 + 1) return CameraIssue::Failure;
        c.pending = false;
        ComPtr<IMFSample> sample;
        DWORD flags;
        {
            std::lock_guard lock(c.callback->mutex);
            sample = std::move(c.callback->sample);
            c.last = c.callback->result;
            flags = c.callback->flags;
        }
        if (FAILED(c.last)) return classify(c.last);
        if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM |
                     MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) {
            c.last = HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED);
            return CameraIssue::Missing;
        }
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(c.last = sample->ConvertToContiguousBuffer(&buffer))) return classify(c.last);
        ComPtr<IMF2DBuffer> image;
        BYTE* data = nullptr;
        LONG stride = c.stride;
        DWORD size = 0;
        const bool locked2D = SUCCEEDED(buffer.As(&image)) && SUCCEEDED(image->Lock2D(&data, &stride));
        if (!locked2D) {
            if (FAILED(c.last = buffer->Lock(&data, nullptr, &size))) return classify(c.last);
            if (stride < 0 && size >= static_cast<DWORD>(-stride) * c.height)
                data += static_cast<size_t>(-stride) * (c.height - 1);
        }
        struct Unlock {
            IMFMediaBuffer* buffer;
            IMF2DBuffer* image;
            ~Unlock() { if (image) image->Unlock2D(); else buffer->Unlock(); }
        } unlock{buffer.Get(), locked2D ? image.Get() : nullptr};
        const size_t pitch = static_cast<size_t>(std::abs(stride));
        if (pitch < c.width * 4 || (!locked2D && size < pitch * c.height))
            return CameraIssue::Failure;
        BYTE* lowest = stride < 0 ? data + static_cast<ptrdiff_t>(stride) * (c.height - 1) : data;
        cv::Mat view(static_cast<int>(c.height), static_cast<int>(c.width), CV_8UC4, lowest, pitch);
        cv::cvtColor(view, c.bgr, cv::COLOR_BGRA2BGR);
        if (stride < 0) cv::flip(c.bgr, c.bgr, 0);
        if (c.settings.rotation) {
            constexpr int rotations[]{0, cv::ROTATE_90_CLOCKWISE, cv::ROTATE_180, cv::ROTATE_90_COUNTERCLOCKWISE};
            cv::rotate(c.bgr, c.transformed, rotations[c.settings.rotation]);
            frame = c.transformed;
        } else frame = c.bgr;
        return CameraIssue::None;
    }
    c.last = HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    return CameraIssue::Timeout;
}
HRESULT Camera::result() const { return impl_->last; }
std::wstring cameraIssueText(CameraIssue issue, HRESULT code) {
    std::wstring description;
    switch (issue) {
    case CameraIssue::Busy: description = L"Another application is using the camera. Protection is suspended."; break;
    case CameraIssue::Missing: description = L"Camera disconnected or missing. Reconnect it to resume."; break;
    case CameraIssue::Access: description = L"Camera access denied. Check Windows camera privacy settings."; break;
    case CameraIssue::Timeout: description = L"The camera stopped delivering frames."; break;
    default: description = L"Windows could not capture a camera frame."; break;
    }
    wchar_t error[20]{};
    swprintf_s(error, L" 0x%08X", static_cast<unsigned>(code));
    return description + error;
}
} // namespace presence
