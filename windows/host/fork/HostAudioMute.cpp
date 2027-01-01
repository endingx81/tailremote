#include "HostAudioMute.h"

#include <windows.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>

namespace tv::fork {
namespace {

using Microsoft::WRL::ComPtr;

// COM may already be initialized on this thread in either apartment;
// only uninitialize when this call took a reference.
struct ComScope {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComScope() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

std::wstring restoreFilePath() {
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) || !local) {
        if (local) CoTaskMemFree(local);
        return {};
    }
    std::wstring path(local);
    CoTaskMemFree(local);
    path += L"\\TailRemote";
    CreateDirectoryW(path.c_str(), nullptr);
    path += L"\\host-mute-restore.txt";
    return path;
}

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                         static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring fromUtf8(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                         static_cast<int>(utf8.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        out.data(), size);
    return out;
}

// Event-context GUID passed to our own SetMute calls so the change
// callback can tell our mute/restore apart from an external volume
// change (volume keys / mixer slider), which carries a different
// (or null) context and unmutes the endpoint in Windows.
const GUID kHostMuteContext = {0x7c3a9e14, 0x5b2d, 0x4f68,
                               {0xa1, 0x90, 0x3d, 0x6e, 0x8b, 0x24, 0x57, 0x0c}};

class VolumeChangeCallback final : public IAudioEndpointVolumeCallback {
public:
    void bind(IAudioEndpointVolume* volume) { volume_ = volume; }
    void disable() { enabled_.store(false); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (!object) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioEndpointVolumeCallback)) {
            *object = static_cast<IAudioEndpointVolumeCallback*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG refs = --refs_;
        if (refs == 0) delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA notify) override {
        if (!enabled_.load() || !notify) return S_OK;
        if (notify->guidEventContext == kHostMuteContext) return S_OK; // our own change
        // External change (volume keys / mixer slider) unmuted the
        // endpoint. Re-mute right here on the cached interface: the
        // endpoint buffer is only tens of milliseconds, so muting
        // before the queued audio reaches the DAC keeps the burst
        // (including the volume-change ding) from leaking as a
        // crackle. No controller lock or device enumeration first.
        if (!notify->bMuted && volume_) {
            volume_->SetMute(TRUE, &kHostMuteContext);
        }
        return S_OK;
    }

private:
    // Not owned: the Watcher holding this callback also holds the
    // volume interface and unregisters before releasing either.
    IAudioEndpointVolume* volume_ = nullptr;
    std::atomic<bool> enabled_{true};
    std::atomic<ULONG> refs_{1};
};

class WasapiMuteBackend final : public HostMuteBackend {
public:
    bool listRenderEndpoints(std::vector<HostMuteRecord>& out) override {
        out.clear();
        ComScope com;
        ComPtr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(&enumerator)))) {
            return false;
        }
        ComPtr<IMMDeviceCollection> devices;
        if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices))) {
            return false;
        }
        UINT count = 0;
        if (FAILED(devices->GetCount(&count))) return false;
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> device;
            if (FAILED(devices->Item(i, &device)) || !device) continue;
            LPWSTR id = nullptr;
            if (FAILED(device->GetId(&id)) || !id) continue;
            std::wstring deviceId(id);
            CoTaskMemFree(id);
            ComPtr<IAudioEndpointVolume> volume;
            if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL,
                                         nullptr, reinterpret_cast<void**>(volume.GetAddressOf()))) ||
                !volume) {
                continue;
            }
            BOOL muted = FALSE;
            if (FAILED(volume->GetMute(&muted))) continue;
            out.push_back(HostMuteRecord{deviceId, muted != FALSE});
        }
        return true;
    }

    bool setMute(const std::wstring& deviceId, bool muted) override {
        ComScope com;
        ComPtr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(&enumerator)))) {
            return false;
        }
        ComPtr<IMMDevice> device;
        if (FAILED(enumerator->GetDevice(deviceId.c_str(), &device)) || !device) return false;
        ComPtr<IAudioEndpointVolume> volume;
        if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL,
                                     nullptr, reinterpret_cast<void**>(volume.GetAddressOf()))) ||
            !volume) {
            return false;
        }
        return SUCCEEDED(volume->SetMute(muted ? TRUE : FALSE, &kHostMuteContext));
    }

    bool startWatching() override {
        std::lock_guard lock(watchMutex_);
        ComScope com;
        ComPtr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(&enumerator)))) {
            return false;
        }
        ComPtr<IMMDeviceCollection> devices;
        if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices))) {
            return false;
        }
        UINT count = 0;
        if (FAILED(devices->GetCount(&count))) return false;
        bool any = false;
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> device;
            if (FAILED(devices->Item(i, &device)) || !device) continue;
            LPWSTR id = nullptr;
            if (FAILED(device->GetId(&id)) || !id) continue;
            std::wstring deviceId(id);
            CoTaskMemFree(id);
            if (watchers_.count(deviceId)) {
                any = true;
                continue;
            }
            ComPtr<IAudioEndpointVolume> volume;
            if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL,
                                         nullptr, reinterpret_cast<void**>(volume.GetAddressOf()))) ||
                !volume) {
                continue;
            }
            ComPtr<VolumeChangeCallback> callback;
            callback.Attach(new VolumeChangeCallback());
            callback->bind(volume.Get());
            if (FAILED(volume->RegisterControlChangeNotify(callback.Get()))) continue;
            watchers_.emplace(std::move(deviceId),
                              Watcher{std::move(volume), std::move(callback)});
            any = true;
        }
        return any;
    }

    void stopWatching() override {
        std::lock_guard lock(watchMutex_);
        // Disable first so an in-flight notification returns at once
        // instead of re-muting while the restore is running.
        for (auto& [id, watcher] : watchers_) watcher.callback->disable();
        for (auto& [id, watcher] : watchers_) {
            watcher.volume->UnregisterControlChangeNotify(watcher.callback.Get());
        }
        watchers_.clear();
    }

    bool saveRestore(const std::vector<HostMuteRecord>& records) override {
        const std::wstring path = restoreFilePath();
        if (path.empty()) return false;
        std::string body;
        for (const auto& record : records) {
            body += record.muted ? '1' : '0';
            body += '\t';
            body += toUtf8(record.deviceId);
            body += '\n';
        }
        const std::wstring tmp = path + L".tmp";
        HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const bool ok = WriteFile(file, body.data(), static_cast<DWORD>(body.size()),
                                  &written, nullptr) &&
                        written == body.size() && FlushFileBuffers(file);
        CloseHandle(file);
        if (!ok) {
            DeleteFileW(tmp.c_str());
            return false;
        }
        return MoveFileExW(tmp.c_str(), path.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    }

    bool loadRestore(std::vector<HostMuteRecord>& out) override {
        out.clear();
        const std::wstring path = restoreFilePath();
        if (path.empty()) return false;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        std::string body;
        char buffer[4096];
        DWORD read = 0;
        while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
            body.append(buffer, read);
        }
        CloseHandle(file);
        size_t pos = 0;
        while (pos < body.size()) {
            size_t end = body.find('\n', pos);
            if (end == std::string::npos) end = body.size();
            const std::string line = body.substr(pos, end - pos);
            pos = end + 1;
            if (line.size() < 3 || line[1] != '\t') continue;
            HostMuteRecord record;
            record.muted = line[0] == '1';
            record.deviceId = fromUtf8(line.substr(2));
            if (!record.deviceId.empty()) out.push_back(std::move(record));
        }
        return !out.empty();
    }

    void clearRestore() override {
        const std::wstring path = restoreFilePath();
        if (!path.empty()) DeleteFileW(path.c_str());
    }

private:
    struct Watcher {
        ComPtr<IAudioEndpointVolume> volume;
        ComPtr<VolumeChangeCallback> callback;
    };
    std::mutex watchMutex_;
    std::map<std::wstring, Watcher> watchers_;
};

HostMuteController& globalController() {
    static HostMuteController controller(std::make_unique<WasapiMuteBackend>());
    return controller;
}

} // namespace

bool HostMuteController::restoreLocked(const std::vector<HostMuteRecord>& records) {
    bool allOk = true;
    for (const auto& record : records) {
        if (!backend_->setMute(record.deviceId, record.muted)) allOk = false;
    }
    return allOk;
}

bool HostMuteController::acquire() {
    std::lock_guard lock(mutex_);
    if (refs_ > 0) {
        ++refs_;
        refreshLocked();
        return true;
    }
    // A previous host process may have died while muted; undo that
    // before taking a fresh snapshot.
    std::vector<HostMuteRecord> stale;
    if (backend_->loadRestore(stale) && !stale.empty()) {
        if (restoreLocked(stale)) backend_->clearRestore();
    }
    std::vector<HostMuteRecord> current;
    if (!backend_->listRenderEndpoints(current) || current.empty()) {
        std::fprintf(stderr, "HostMute: no active render endpoints to mute\n");
        return false;
    }
    saved_ = current;
    // Persist before muting: if we crash after this point, the next
    // acquire restores from this file.
    backend_->saveRestore(saved_);
    refs_ = 1;
    // Start watching BEFORE muting: Windows unmutes the endpoint
    // when the volume keys or the mixer slider are used, and the
    // watcher re-mutes synchronously in the notification. Arming it
    // first leaves no unguarded gap between our mute and the watch.
    backend_->startWatching();
    bool anyMuted = false;
    for (const auto& record : saved_) {
        if (backend_->setMute(record.deviceId, true)) anyMuted = true;
    }
    if (!anyMuted) {
        backend_->stopWatching();
        backend_->clearRestore();
        saved_.clear();
        refs_ = 0;
        std::fprintf(stderr, "HostMute: could not mute any render endpoint\n");
        return false;
    }
    return true;
}

void HostMuteController::refreshLocked() {
    if (refs_ <= 0) return;
    std::vector<HostMuteRecord> current;
    if (!backend_->listRenderEndpoints(current)) return;
    std::vector<HostMuteRecord> added;
    for (const auto& record : current) {
        const bool known = std::any_of(saved_.begin(), saved_.end(), [&](const HostMuteRecord& s) {
            return s.deviceId == record.deviceId;
        });
        if (!known) {
            added.push_back(record);
        } else if (!record.muted) {
            // An external volume change unmuted this endpoint while we
            // hold the mute; the volume level change stands, but the
            // host speakers stay silent.
            backend_->setMute(record.deviceId, true);
        }
    }
    if (added.empty()) return;
    saved_.insert(saved_.end(), added.begin(), added.end());
    backend_->saveRestore(saved_);
    // Watch the new endpoints before muting them, same as acquire.
    backend_->startWatching();
    for (const auto& record : added) backend_->setMute(record.deviceId, true);
}

void HostMuteController::refresh() {
    std::lock_guard lock(mutex_);
    refreshLocked();
}

void HostMuteController::release() {
    std::lock_guard lock(mutex_);
    if (refs_ <= 0) return;
    if (--refs_ > 0) return;
    // Stop watching before restoring so the restore itself is not
    // treated as an external unmute to re-assert.
    backend_->stopWatching();
    if (restoreLocked(saved_)) {
        backend_->clearRestore();
    }
    // On restore failure the file stays behind so the next acquire
    // retries the restore instead of snapshotting our own mute.
    saved_.clear();
}

void HostMuteLease::setActive(bool active) {
    if (active == active_) return;
    if (active) {
        active_ = globalController().acquire();
    } else {
        globalController().release();
        active_ = false;
    }
}

void refreshHostMute() {
    globalController().refresh();
}

} // namespace tv::fork
