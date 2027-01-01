#pragma once
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace tv::fork {

// One render endpoint's mute state as it was before we muted it.
struct HostMuteRecord {
    std::wstring deviceId;
    bool muted = false;
};

// Backend seam so the refcount/restore logic can be unit-tested with a
// fake instead of real WASAPI endpoints.
class HostMuteBackend {
public:
    virtual ~HostMuteBackend() = default;
    // Current mute state of every active render endpoint.
    virtual bool listRenderEndpoints(std::vector<HostMuteRecord>& out) = 0;
    virtual bool setMute(const std::wstring& deviceId, bool muted) = 0;
    // Persist the restore records BEFORE muting, so a host crash while
    // muted can be undone on the next acquire.
    virtual bool saveRestore(const std::vector<HostMuteRecord>& records) = 0;
    virtual bool loadRestore(std::vector<HostMuteRecord>& out) = 0;
    virtual void clearRestore() = 0;
    // Watch for external volume/mute changes on the render endpoints
    // (volume keys or the mixer slider unmute the endpoint in
    // Windows). An external unmute must be re-muted synchronously
    // inside the change notification itself, on the cached endpoint
    // interface: routing it through the controller first (lock,
    // re-enumerate every endpoint, then mute) leaves a window where
    // a burst of sound leaks from the host speakers as a crackle.
    // Changes made through setMute itself must not be treated as
    // external. Idempotent: calling again registers any endpoint
    // that appeared since the last call.
    virtual bool startWatching() { return true; }
    virtual void stopWatching() {}
};

// Refcounted host-speaker mute. The first acquire saves every active
// render endpoint's mute state and mutes them all; the last release
// restores the saved states. While held, external volume changes are
// watched: Windows unmutes the endpoint when the volume keys or the
// mixer slider are used, so the backend re-mutes it synchronously in
// the change notification, before any controller round-trip could
// let a crackle of sound leak (the volume level change itself is
// left alone). Watching starts before the initial mute so there is
// no unguarded gap. WASAPI
// loopback capture taps the mix before the endpoint mute stage, so
// the captured stream sent to the viewer is unaffected (master
// volume level is a different stage and is deliberately not
// touched).
class HostMuteController {
public:
    explicit HostMuteController(std::unique_ptr<HostMuteBackend> backend)
        : backend_(std::move(backend)) {}

    bool acquire();
    // Mute any endpoint that appeared (or became active) since acquire,
    // e.g. a headset plugged in mid-session becoming the default, and
    // re-mute any known endpoint an external volume change unmuted.
    void refresh();
    void release();
    int refs() const {
        std::lock_guard lock(mutex_);
        return refs_;
    }

private:
    void refreshLocked();
    bool restoreLocked(const std::vector<HostMuteRecord>& records);

    std::unique_ptr<HostMuteBackend> backend_;
    // Recursive: an endpoint-change callback can arrive on the same
    // thread that is already inside acquire/refresh.
    mutable std::recursive_mutex mutex_;
    int refs_ = 0;
    std::vector<HostMuteRecord> saved_;
};

// Per-session lease on the process-wide controller. setActive is
// idempotent; destruction releases.
class HostMuteLease {
public:
    HostMuteLease() = default;
    ~HostMuteLease() { setActive(false); }
    HostMuteLease(const HostMuteLease&) = delete;
    HostMuteLease& operator=(const HostMuteLease&) = delete;

    void setActive(bool active);
    bool active() const { return active_; }

private:
    bool active_ = false;
};

// Called when the default render endpoint changes mid-session so a
// newly-default endpoint is muted too. No-op when nothing is muted.
void refreshHostMute();

} // namespace tv::fork
