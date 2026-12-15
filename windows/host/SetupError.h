#pragma once
#include <cstdint>
#include <string>

namespace tv {

enum class SetupStage : uint8_t {
    None = 0,
    InvalidInstallDir = 1,
    ExtractPayload = 2,
    PrepareInstallDir = 3,
    HardenPermissions = 4,
    CopyFiles = 5,
    ServiceOpenScm = 6,
    ServiceConfig = 7,
    ServiceStart = 8,
    ServiceLaunch = 9,
    ServiceRemove = 10,
    Uninstall = 11,
};

constexpr uint32_t kSetupErrorMagic = 0x2C000000u;
constexpr uint32_t kSetupErrorMagicMask = 0xFC000000u;
constexpr uint32_t kSetupStageShift = 20u;
constexpr uint32_t kSetupStageMask = 0x3Fu;
constexpr uint32_t kSetupWinErrMask = 0xFFFFFu;

constexpr uint32_t packSetupError(SetupStage stage, uint32_t winErr = 0) noexcept {
    const uint32_t s = static_cast<uint32_t>(stage) & kSetupStageMask;
    const uint32_t e = winErr > kSetupWinErrMask ? kSetupWinErrMask : winErr;
    return kSetupErrorMagic | (s << kSetupStageShift) | e;
}

constexpr SetupStage unpackSetupStage(uint32_t code) noexcept {
    return static_cast<SetupStage>((code >> kSetupStageShift) & kSetupStageMask);
}

constexpr uint32_t unpackSetupWinErr(uint32_t code) noexcept {
    return code & kSetupWinErrMask;
}

constexpr bool isPackedSetupError(uint32_t code) noexcept {
    return (code & kSetupErrorMagicMask) == kSetupErrorMagic &&
           unpackSetupStage(code) != SetupStage::None;
}

inline std::wstring formatSetupError(uint32_t code) {
    if (!isPackedSetupError(code)) {
        return L"Setup operation failed (code " + std::to_wstring(code) + L").";
    }
    const wchar_t* prefix = L"Setup operation failed";
    switch (unpackSetupStage(code)) {
    case SetupStage::InvalidInstallDir:
        prefix = L"Invalid install folder";
        break;
    case SetupStage::ExtractPayload:
        prefix = L"Payload extraction failed";
        break;
    case SetupStage::PrepareInstallDir:
        prefix = L"Install directory setup failed";
        break;
    case SetupStage::HardenPermissions:
        prefix = L"Install directory permission setup failed";
        break;
    case SetupStage::CopyFiles:
        prefix = L"File copy failed";
        break;
    case SetupStage::ServiceOpenScm:
        prefix = L"Files installed, but service manager access failed";
        break;
    case SetupStage::ServiceConfig:
        prefix = L"Files installed, but Remote Unlock service configuration failed";
        break;
    case SetupStage::ServiceStart:
        prefix = L"Files installed, but Remote Unlock service startup failed";
        break;
    case SetupStage::ServiceLaunch:
        prefix = L"Files installed, but Remote Unlock service helper launch failed";
        break;
    case SetupStage::ServiceRemove:
        prefix = L"Remote Unlock service removal failed";
        break;
    case SetupStage::Uninstall:
        prefix = L"Uninstall failed";
        break;
    case SetupStage::None:
        break;
    }
    const uint32_t winErr = unpackSetupWinErr(code);
    if (winErr != 0) {
        return std::wstring(prefix) + L" (Windows error " + std::to_wstring(winErr) + L").";
    }
    return std::wstring(prefix) + L".";
}

struct ServiceStatusInfo {
    uint32_t currentState = 0;
    uint32_t win32ExitCode = 0;
};

constexpr uint32_t kSvcStopped = 1u;
constexpr uint32_t kSvcStartPending = 2u;
constexpr uint32_t kSvcStopPending = 3u;
constexpr uint32_t kSvcRunning = 4u;
constexpr uint32_t kSvcContinuePending = 5u;

constexpr uint32_t kWinErrFileNotFound = 2u;
constexpr uint32_t kWinErrPathNotFound = 3u;
constexpr uint32_t kWinErrServiceAlreadyRunning = 1056u;
constexpr uint32_t kWinErrServiceDoesNotExist = 1060u;
constexpr uint32_t kWinErrServiceNotActive = 1062u;
constexpr uint32_t kWinErrServiceMarkedForDelete = 1072u;
constexpr uint32_t kWinErrTimeout = 1460u;

template <typename Ops>
uint32_t runInstallServiceFlow(Ops& ops) {
    if (uint32_t err = ops.openScm()) {
        return packSetupError(SetupStage::ServiceOpenScm, err);
    }

    const uint32_t openErr = ops.openService();
    if (openErr == kWinErrServiceDoesNotExist) {
        if (uint32_t createErr = ops.createService()) {
            return packSetupError(SetupStage::ServiceConfig, createErr);
        }
    } else if (openErr != 0) {
        return packSetupError(SetupStage::ServiceConfig, openErr);
    } else {
        if (uint32_t cfgErr = ops.changeConfig()) {
            const bool recoverableErr =
                cfgErr == kWinErrFileNotFound ||
                cfgErr == kWinErrPathNotFound ||
                cfgErr == kWinErrServiceMarkedForDelete;
            if (!recoverableErr) {
                return packSetupError(SetupStage::ServiceConfig, cfgErr);
            }
            ServiceStatusInfo st{};
            if (ops.queryStatus(st) != 0 || st.currentState != kSvcStopped) {
                return packSetupError(SetupStage::ServiceConfig, cfgErr);
            }
            if (cfgErr == kWinErrFileNotFound || cfgErr == kWinErrPathNotFound) {
                const uint32_t delErr = ops.deleteService();
                if (delErr != 0 && delErr != kWinErrServiceMarkedForDelete) {
                    return packSetupError(SetupStage::ServiceConfig, cfgErr);
                }
            }
            ops.closeService();
            uint32_t createErr = 0;
            for (int attempt = 0; attempt <= 10; ++attempt) {
                createErr = ops.createService();
                if (createErr == 0) break;
                if (createErr != kWinErrServiceMarkedForDelete || attempt == 10) break;
                ops.sleepMs(100);
            }
            if (createErr != 0) {
                return packSetupError(SetupStage::ServiceConfig, createErr);
            }
        }
    }

    ops.setDescription();

    ServiceStatusInfo st{};
    if (uint32_t qErr = ops.queryStatus(st)) {
        return packSetupError(SetupStage::ServiceStart, qErr);
    }
    if (st.currentState == kSvcRunning) return 0;

    if (st.currentState == kSvcStopPending) {
        for (int i = 0; i < 50 && st.currentState == kSvcStopPending; ++i) {
            ops.sleepMs(100);
            if (uint32_t qErr = ops.queryStatus(st)) {
                return packSetupError(SetupStage::ServiceStart, qErr);
            }
        }
        if (st.currentState == kSvcRunning) return 0;
        if (st.currentState == kSvcStopPending) {
            return packSetupError(SetupStage::ServiceStart, kWinErrTimeout);
        }
    }

    if (st.currentState != kSvcStartPending && st.currentState != kSvcContinuePending) {
        const uint32_t startErr = ops.startService();
        if (startErr != 0 && startErr != kWinErrServiceAlreadyRunning) {
            return packSetupError(SetupStage::ServiceStart, startErr);
        }
    }

    for (int i = 0; i < 50; ++i) {
        ops.sleepMs(100);
        if (uint32_t qErr = ops.queryStatus(st)) {
            return packSetupError(SetupStage::ServiceStart, qErr);
        }
        if (st.currentState == kSvcRunning) return 0;
        if (st.currentState == kSvcStopped) {
            return packSetupError(SetupStage::ServiceStart,
                                  st.win32ExitCode ? st.win32ExitCode : kWinErrServiceNotActive);
        }
    }
    return packSetupError(SetupStage::ServiceStart, kWinErrTimeout);
}

} // namespace tv
