#pragma once
// Fork module (see FORK.md): read and apply this PC's Windows Wake-on-LAN
// settings (adapter WakeOnMagicPacket, device wake arming, Fast Startup).
// Reading needs no admin rights; applying runs one elevated PowerShell
// helper (UAC prompt for that action only) and reports per-step results.
// BIOS/UEFI WoL cannot be changed from Windows; the help text covers it.
#include <string>
#include <vector>

namespace tv::fork {

struct WolAdapterInfo {
    std::wstring friendlyName; // e.g. "Ethernet"
    std::wstring description;  // e.g. "Realtek Gaming 2.5GbE Family Controller"
    std::wstring mac;          // AA:BB:CC:11:22:33
    std::wstring guid;         // NetCfgInstanceId, for registry fallback
    bool driverExposesMagic = false; // Ndi params register WakeOnMagicPacket
    std::wstring driverProvider;     // e.g. Microsoft (inbox) vs Realtek
    bool up = false;
    int magicPacket = -1;      // WakeOnMagicPacket: -1 unknown, 0 off, 1 on
    bool wakeArmedKnown = false;
    bool wakeArmed = false;    // powercfg /devicequery wake_armed lists it
    std::wstring note;         // why a value could not be read, if any
};

struct WolSetupStatus {
    std::vector<WolAdapterInfo> adapters; // wired adapters, up first
    int fastStartup = -1;                 // HiberbootEnabled: -1 unknown, 0 off, 1 on
    std::wstring error;                   // set when enumeration failed
};

// Read current state. Never changes anything.
WolSetupStatus queryWolSetupStatus();

struct WolSetupResult {
    bool ok = false;
    std::vector<std::wstring> lines; // per-step result lines for display
    std::wstring error;              // elevation/launch failure reason
};

// Apply (enable=true) or undo (enable=false) WoL settings for one adapter:
// WakeOnMagicPacket, powercfg device wake arming, and Fast Startup
// (off when enabling, back on when disabling). Blocks while the elevated
// helper runs; call from a worker thread. `owner` is the UAC prompt parent
// (HWND as void* to keep this header light; may be nullptr).
WolSetupResult applyWolSetup(const WolAdapterInfo &adapter, bool enable, void *owner);

// --- Pure helpers (unit tested) ---
// PowerShell single-quote escaping.
std::wstring psQuote(const std::wstring &value);
// The elevated helper script; writes "OK|..."/"FAIL|..." lines to resultPath.
std::wstring buildWolSetupScript(const std::wstring &friendlyName,
                                 const std::wstring &description, bool enable,
                                 const std::wstring &resultPath,
                                 const std::wstring &adapterGuid = L"");
// True when `powercfg /devicequery wake_armed` output lists deviceName.
bool wakeArmedLists(const std::wstring &powercfgOutput, const std::wstring &deviceName);

} // namespace tv::fork
