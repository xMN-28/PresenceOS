#include "engine/local.hpp"
#include <sddl.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace presence {
namespace {
std::vector<BYTE> userToken(HANDLE process) {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return {};
    Handle token(raw);
    DWORD size = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    if (!GetTokenInformation(token.get(), TokenUser, buffer.data(), size, &size)) return {};
    return buffer;
}
PSID sid(const std::vector<BYTE>& token) {
    return token.empty() ? nullptr : reinterpret_cast<const TOKEN_USER*>(token.data())->User.Sid;
}
std::wstring currentSid() {
    auto token = userToken(GetCurrentProcess());
    LPWSTR value = nullptr;
    if (!sid(token) || !ConvertSidToStringSidW(sid(token), &value))
        throw std::runtime_error("Cannot read Windows account identity.");
    std::wstring result(value);
    LocalFree(value);
    return result;
}
struct UserSecurity {
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
    UserSecurity() {
        const std::wstring dacl = L"D:P(A;;GA;;;" + currentSid() + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                dacl.c_str(), SDDL_REVISION_1, &attributes.lpSecurityDescriptor, nullptr))
            throw std::runtime_error("Cannot restrict local channel to the Windows account.");
    }
    ~UserSecurity() { LocalFree(attributes.lpSecurityDescriptor); }
};
struct StoredSettings { uint32_t version = 2; Settings value; };
constexpr uint32_t templateVersion = 0x53463101;
}

bool valid(const Settings& s) {
    const auto flag = [](uint32_t value) { return value <= 1; };
    const auto range = [](uint32_t value, uint32_t low, uint32_t high) {
        return value >= low && value <= high;
    };
    const auto& b = s.seat;
    return flag(s.startup) && flag(s.startHidden) && flag(s.closeToTray) && flag(s.automatic) &&
           flag(s.powerOff) && flag(s.mute) && flag(s.gameMode) && flag(s.autoGame) && flag(s.history) &&
           flag(s.mirror) && flag(s.activeChallenge) && range(s.absenceMs, 500, 10000) && range(s.normalFps, 1, 8) &&
           range(s.gameFps, 1, s.normalFps) && range(s.authFps, 4, 15) &&
           range(s.faceSeconds, 5, 120) && range(s.recoveryCount, 3, 12) &&
           (s.recoveryKey == VK_OEM_PERIOD || s.recoveryKey == VK_OEM_COMMA ||
            s.recoveryKey == VK_DECIMAL || (s.recoveryKey >= VK_F5 && s.recoveryKey <= VK_F11)) &&
           s.nativeLockMinutes <= 240 &&
           ((s.width == 640 && s.height == 480) || (s.width == 1280 && s.height == 720) ||
            (s.width == 320 && s.height == 240)) && s.rotation <= 3 &&
           range(s.similarity, 36, 85) && b.x >= 0 && b.y >= 0 &&
           b.w >= .15f && b.h >= .15f && b.x + b.w <= 1.001f && b.y + b.h <= 1.001f &&
           wmemchr(s.cameraId, 0, std::size(s.cameraId)) != nullptr;
}

std::wstring localObjectName(std::wstring_view suffix) {
    return L"Local\\PresenceOS.1." + currentSid() + L"." + std::wstring(suffix);
}
bool sameUserAndSession(HWND window) {
    DWORD pid = 0, peerSession = 0, ownSession = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid || !ProcessIdToSessionId(pid, &peerSession) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &ownSession) || peerSession != ownSession)
        return false;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) return false;
    const auto peer = userToken(process.get()), self = userToken(GetCurrentProcess());
    return sid(peer) && sid(self) && EqualSid(sid(peer), sid(self));
}
HWND settingsWindow() {
    const HWND broker = FindWindowW(settingsClass, nullptr);
    if (!broker || !sameUserAndSession(broker)) return nullptr;
    const auto window = static_cast<HWND>(GetPropW(broker, L"PresenceOS.MainWindow"));
    return window && sameUserAndSession(window) ? window : broker;
}

SharedChannel::~SharedChannel() { if (view_) UnmapViewOfFile(view_); }
bool SharedChannel::open(bool writer) {
    if (view_) return true;
    const auto map = localObjectName(L"status-v2"), lock = localObjectName(L"status-lock-v2");
    if (writer) {
        UserSecurity security;
        mutex_.reset(CreateMutexW(&security.attributes, FALSE, lock.c_str()));
        mapping_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &security.attributes, PAGE_READWRITE,
                                         0, sizeof(Shared), map.c_str()));
    } else {
        mutex_.reset(OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, lock.c_str()));
        mapping_.reset(OpenFileMappingW(FILE_MAP_READ, FALSE, map.c_str()));
    }
    if (!mutex_ || !mapping_) return false;
    view_ = static_cast<Shared*>(MapViewOfFile(mapping_.get(), writer ? FILE_MAP_WRITE : FILE_MAP_READ,
                                              0, 0, sizeof(Shared)));
    return view_ != nullptr;
}
void SharedChannel::publish(const Status& status, const Preview* preview) {
    if (!view_) return;
    const DWORD result = WaitForSingleObject(mutex_.get(), 10);
    if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED) return;
    if (preview) view_->preview = *preview;
    else if (view_->status.hasPreview && !status.hasPreview) view_->preview = {};
    view_->status = status;
    ReleaseMutex(mutex_.get());
}
bool SharedChannel::read(Status& status, Preview* preview) {
    if (!view_) return false;
    const auto result = WaitForSingleObject(mutex_.get(), 0);
    if (result == WAIT_ABANDONED) {
        ReleaseMutex(mutex_.get());
        return false;
    }
    if (result != WAIT_OBJECT_0) return false;
    status = view_->status;
    if (preview) {
        if (status.hasPreview) *preview = view_->preview;
        else preview->width = preview->height = 0;
    }
    ReleaseMutex(mutex_.get());
    return status.protocol == 2;
}

fs::path executableDirectory() {
    std::wstring image(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, image.data(), static_cast<DWORD>(image.size()));
    if (!length || length == image.size()) throw std::runtime_error("Cannot locate application files.");
    image.resize(length);
    return fs::path(image).parent_path();
}
fs::path dataDirectory() {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path)))
        throw std::runtime_error("Cannot locate Local AppData.");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> storage(path, CoTaskMemFree);
    return fs::path(path) / L"PresenceOS";
}
bool atomicWrite(const fs::path& path, std::span<const uint8_t> bytes) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    if (error) return false;
    auto temporary = path;
    temporary += L".new";
    Handle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written = 0;
    const bool ok = file && WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()),
                                      &written, nullptr) && written == bytes.size() &&
                    FlushFileBuffers(file.get());
    file.reset();
    if (ok && MoveFileExW(temporary.c_str(), path.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temporary.c_str());
    return false;
}
std::vector<uint8_t> readFile(const fs::path& path, size_t limit) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {};
    const auto length = file.tellg();
    if (length <= 0 || length > static_cast<std::streamoff>(limit)) return {};
    file.seekg(0);
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    return file.read(reinterpret_cast<char*>(bytes.data()), length) ? std::move(bytes) : std::vector<uint8_t>{};
}
bool writeProtected(const fs::path& path, std::span<const uint8_t> bytes) {
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), const_cast<BYTE*>(bytes.data())}, output{};
    if (!CryptProtectData(&input, L"PresenceOS", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) return false;
    const std::unique_ptr<BYTE, decltype(&LocalFree)> allocation(output.pbData, LocalFree);
    return atomicWrite(path, {output.pbData, output.cbData});
}
std::vector<uint8_t> readProtected(const fs::path& path, size_t maxSize) {
    auto bytes = readFile(path, maxSize + 4096);
    if (bytes.empty()) return {};
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), bytes.data()}, output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
    const std::unique_ptr<BYTE, decltype(&LocalFree)> allocation(output.pbData, LocalFree);
    std::vector<uint8_t> result;
    if (output.cbData <= maxSize) result.assign(output.pbData, output.pbData + output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    return result;
}
Settings loadSettings(bool& corrupt) {
    const auto path = dataDirectory() / L"settings.dpapi";
    StoredSettings stored;
    auto bytes = readProtected(path, sizeof(stored));
    if (bytes.size() == sizeof(stored)) {
        std::memcpy(&stored, bytes.data(), sizeof(stored));
        if (stored.version == 2 && valid(stored.value)) return stored.value;
    } else if (bytes.size() == offsetof(StoredSettings, value) + offsetof(Settings, activeChallenge)) {
        std::memcpy(&stored, bytes.data(), bytes.size());
        if (stored.version == 1 && valid(stored.value)) return stored.value;
    }
    std::error_code error;
    corrupt = fs::exists(path, error) || bool(error);
    return {};
}
bool saveSettings(const Settings& settings) {
    const StoredSettings stored{2, settings};
    return valid(settings) && writeProtected(dataDirectory() / L"settings.dpapi",
        {reinterpret_cast<const uint8_t*>(&stored), sizeof(stored)});
}
std::vector<float> loadTemplates(bool& corrupt) {
    const auto path = dataDirectory() / L"face.dpapi";
    constexpr size_t length = sampleCount * templateDimensions;
    auto bytes = readProtected(path, sizeof(templateVersion) + length * sizeof(float));
    uint32_t version = 0;
    if (bytes.size() == sizeof(version) + length * sizeof(float)) {
        std::memcpy(&version, bytes.data(), sizeof(version));
        if (version == templateVersion) {
            std::vector<float> result(length);
            std::memcpy(result.data(), bytes.data() + sizeof(version), length * sizeof(float));
            SecureZeroMemory(bytes.data(), bytes.size());
            bool normalized = true;
            for (size_t start = 0; start < length; start += templateDimensions) {
                double squared = 0;
                for (size_t i = start; i < start + templateDimensions; ++i) squared += result[i] * result[i];
                normalized &= std::isfinite(squared) && squared > .98 && squared < 1.02;
            }
            if (normalized) return result;
        }
    }
    std::error_code error;
    corrupt = fs::exists(path, error) || bool(error);
    return {};
}
bool saveTemplates(std::span<const float> templates) {
    if (templates.size() != sampleCount * templateDimensions) return false;
    std::vector<uint8_t> data(sizeof(templateVersion) + templates.size_bytes());
    std::memcpy(data.data(), &templateVersion, sizeof(templateVersion));
    std::memcpy(data.data() + sizeof(templateVersion), templates.data(), templates.size_bytes());
    const bool saved = writeProtected(dataDirectory() / L"face.dpapi", data);
    SecureZeroMemory(data.data(), data.size());
    return saved;
}
bool setStartup(bool enabled) {
    HKEY key = nullptr;
    const auto result = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                                       0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (result != ERROR_SUCCESS) return false;
    LSTATUS status;
    if (enabled) {
        const auto value = L"\"" + (executableDirectory() / L"PresenceOS.exe").wstring() + L"\" --startup";
        status = RegSetValueExW(key, L"PresenceOS", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(value.c_str()), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    } else {
        status = RegDeleteValueW(key, L"PresenceOS");
        if (status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}
bool sendCommand(HWND sender, Action action, const Settings* settings) {
    HWND target = FindWindowW(engineClass, nullptr);
    if (!target || !sameUserAndSession(target)) return false;
    Command command{action, settings ? *settings : Settings{}};
    COPYDATASTRUCT packet{commandTag, sizeof(command), &command};
    DWORD_PTR result = 0;
    return SendMessageTimeoutW(target, WM_COPYDATA, reinterpret_cast<WPARAM>(sender),
                               reinterpret_cast<LPARAM>(&packet),
                               SMTO_ABORTIFHUNG | SMTO_BLOCK, 1600, &result) && result != 0;
}
bool launch(const fs::path& path, std::wstring_view arguments) {
    std::wstring command = L"\"" + path.wstring() + L"\" " + std::wstring(arguments);
    STARTUPINFOW startup{sizeof(startup)};
    wchar_t desktop[256]{};
    if (GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME,
                                  desktop, sizeof(desktop), nullptr))
        startup.lpDesktop = desktop;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &startup, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}
} // namespace presence
