#pragma once
// Fork module (see FORK.md): manual Wake-on-LAN target entries for the
// Windows panel. Entries are stored on this PC only, in
// %LOCALAPPDATA%\TailRemote\wol-targets.json (fork::load/saveClientWolTargets).
// The panel main window lists the entries as cards under My Devices;
// this module supplies the entry data, the wake/delete actions and the
// editor window (add/edit, this PC's WoL settings, help).
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace tv::fork {

// Posted to the panel window after a card wake finishes and after the
// stored entries change in the editor window, so the main panel can
// repaint / refit its WoL section.
constexpr UINT kWolWakeDoneMessage = WM_APP + 30;
constexpr UINT kWolEntriesChangedMessage = WM_APP + 31;

struct WolPanelEntry {
    std::wstring name;
    std::wstring address; // Host name, DDNS name, or IPv4 address
    std::wstring ports; // display text, e.g. L"40007, 40009"
    std::wstring mac; // Canonical XX:XX:XX:XX:XX:XX
    std::wstring subtitle; // ipTIME entries: ready-made card subtitle
};

// Stored entries for the panel cards (cached; re-read when the file
// changes, e.g. after the editor window saves).
std::vector<WolPanelEntry> wolPanelEntries();

// Send the magic packet for entry `index` from this PC (async). The
// result is kept as per-entry feedback for the card subtitle and
// kWolWakeDoneMessage is posted to `owner` when done.
void wakeWolPanelEntry(HWND owner, bool korean, int index);
bool wolPanelWaking(int index);
// Feedback text for the card subtitle while it is fresh; false when none.
bool wolPanelFeedback(int index, std::wstring &textOut, bool &errorOut);

// Delete entry `index` from the stored list. Returns false with an
// error message when the save fails.
bool deleteWolPanelEntry(int index, std::wstring *errorOut = nullptr);

// Open (or focus) the WoL editor window owned by the panel window.
// `selectIndex` preselects an entry for editing; `newEntry` starts a
// blank form for adding one.
void openWolTargetsPanel(HWND owner, bool korean, int selectIndex = -1,
                         bool newEntry = false);
// Feed the panel message loop; returns true when the message was consumed.
bool handleWolTargetsMessage(MSG &msg);

} // namespace tv::fork
