#include "../host/fork/HostAudioMute.h"

#include <cstdio>
#include <map>
#include <memory>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* name) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", name);
        ++failures;
    }
}

struct FakeBackend final : tv::fork::HostMuteBackend {
    std::map<std::wstring, bool> endpoints; // deviceId -> muted
    std::vector<tv::fork::HostMuteRecord> restoreFile;
    bool failSetMute = false;

    bool listRenderEndpoints(std::vector<tv::fork::HostMuteRecord>& out) override {
        out.clear();
        for (const auto& [id, muted] : endpoints) out.push_back({id, muted});
        return true;
    }
    bool setMute(const std::wstring& deviceId, bool muted) override {
        if (failSetMute) return false;
        auto it = endpoints.find(deviceId);
        if (it == endpoints.end()) return false;
        if (muted) sawMute = true;
        it->second = muted;
        return true;
    }
    bool saveRestore(const std::vector<tv::fork::HostMuteRecord>& records) override {
        restoreFile = records;
        return true;
    }
    bool loadRestore(std::vector<tv::fork::HostMuteRecord>& out) override {
        out = restoreFile;
        return !out.empty();
    }
    void clearRestore() override { restoreFile.clear(); }

    bool watching = false;
    bool watchArmedBeforeMute = false;
    bool sawMute = false;
    bool startWatching() override {
        if (!sawMute) watchArmedBeforeMute = true;
        watching = true;
        return true;
    }
    void stopWatching() override { watching = false; }
    // Windows unmutes the endpoint when the volume keys or the mixer
    // slider are used, then notifies listeners. The backend contract
    // is to re-mute synchronously inside that notification, before
    // any controller round-trip, so no crackle leaks.
    void simulateVolumeKeyUnmute(const std::wstring& deviceId) {
        endpoints[deviceId] = false;
        if (watching) endpoints[deviceId] = true; // synchronous re-mute
    }
};
} // namespace

int main() {
    using tv::fork::HostMuteController;

    // Acquire mutes every endpoint, release restores the original mix
    // (one was already muted by the user and must stay muted).
    {
        auto backend = std::make_unique<FakeBackend>();
        backend->endpoints = {{L"speakers", false}, {L"headset", true}};
        FakeBackend* fake = backend.get();
        HostMuteController controller(std::move(backend));
        check(controller.acquire(), "acquire succeeds");
        check(fake->endpoints[L"speakers"] && fake->endpoints[L"headset"],
              "all endpoints muted while held");
        check(fake->restoreFile.size() == 2, "restore records persisted before mute");
        controller.release();
        check(!fake->endpoints[L"speakers"] && fake->endpoints[L"headset"],
              "original mute states restored");
        check(fake->restoreFile.empty(), "restore file cleared after restore");
        check(controller.refs() == 0, "refs back to zero");
    }

    // Refcount: a second session keeps the mute; only the last release
    // restores, and the snapshot is the pre-mute state, not our mute.
    {
        auto backend = std::make_unique<FakeBackend>();
        backend->endpoints = {{L"speakers", false}};
        FakeBackend* fake = backend.get();
        HostMuteController controller(std::move(backend));
        check(controller.acquire() && controller.acquire(), "two acquires succeed");
        controller.release();
        check(fake->endpoints[L"speakers"], "still muted with one session left");
        controller.release();
        check(!fake->endpoints[L"speakers"], "restored after last session");
        controller.release();
        check(controller.refs() == 0, "extra release is a no-op");
    }

    // An endpoint appearing mid-session is muted by refresh and its
    // original state joins the restore set.
    {
        auto backend = std::make_unique<FakeBackend>();
        backend->endpoints = {{L"speakers", false}};
        FakeBackend* fake = backend.get();
        HostMuteController controller(std::move(backend));
        check(controller.acquire(), "acquire before device appears");
        fake->endpoints[L"usb-headset"] = false;
        controller.refresh();
        check(fake->endpoints[L"usb-headset"], "new endpoint muted by refresh");
        check(fake->restoreFile.size() == 2, "new endpoint added to restore records");
        controller.release();
        check(!fake->endpoints[L"speakers"] && !fake->endpoints[L"usb-headset"],
              "both endpoints restored");
    }

    // A volume-key/slider change unmutes the endpoint in Windows;
    // while the mute is held it is re-asserted at once, and after
    // release the watcher is gone so external changes stand.
    {
        auto backend = std::make_unique<FakeBackend>();
        backend->endpoints = {{L"speakers", false}, {L"headset", false}};
        FakeBackend* fake = backend.get();
        HostMuteController controller(std::move(backend));
        check(controller.acquire(), "acquire before volume change");
        check(fake->watchArmedBeforeMute,
              "watcher armed before the initial mute (no unguarded gap)");
        fake->simulateVolumeKeyUnmute(L"speakers");
        check(fake->endpoints[L"speakers"],
              "volume-key unmute is re-muted while held");
        fake->simulateVolumeKeyUnmute(L"headset");
        check(fake->endpoints[L"headset"],
              "second endpoint volume-key unmute is re-muted while held");
        controller.release();
        check(!fake->endpoints[L"speakers"] && !fake->endpoints[L"headset"],
              "original states restored after volume changes");
        fake->simulateVolumeKeyUnmute(L"speakers");
        check(!fake->endpoints[L"speakers"],
              "no re-mute after release (watcher stopped)");
    }

    // Stale restore file from a crashed host process is undone on the
    // next acquire instead of being snapshotted as the original state.
    {
        auto backend = std::make_unique<FakeBackend>();
        backend->endpoints = {{L"speakers", true}}; // left muted by the crash
        backend->restoreFile = {{L"speakers", false}};
        FakeBackend* fake = backend.get();
        HostMuteController controller(std::move(backend));
        check(controller.acquire(), "acquire after crash succeeds");
        check(fake->endpoints[L"speakers"], "muted again for the new session");
        controller.release();
        check(!fake->endpoints[L"speakers"], "pre-crash state restored, not the crash mute");
    }

    // No endpoints / mute failure: acquire reports failure and leaves
    // no restore file or refcount behind.
    {
        auto backend = std::make_unique<FakeBackend>();
        FakeBackend* fake = backend.get();
        HostMuteController controller(std::move(backend));
        check(!controller.acquire(), "acquire fails with no endpoints");
        check(controller.refs() == 0 && fake->restoreFile.empty(),
              "failed acquire leaves nothing behind");

        fake->endpoints = {{L"speakers", false}};
        fake->failSetMute = true;
        check(!controller.acquire(), "acquire fails when mute is refused");
        check(controller.refs() == 0 && fake->restoreFile.empty(),
              "refused mute leaves nothing behind");
    }

    if (failures == 0) std::printf("test_host_mute: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
