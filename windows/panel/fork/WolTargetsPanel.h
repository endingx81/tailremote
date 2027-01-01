#pragma once
// Fork module (see FORK.md): manual Wake-on-LAN target entries for the
// Windows panel. Entries are stored on this PC only, in
// %LOCALAPPDATA%\TailRemote\wol-targets.json (fork::load/saveClientWolTargets).
#include <windows.h>

namespace tv::fork {

// Open (or focus) the WoL targets window owned by the panel window.
void openWolTargetsPanel(HWND owner, bool korean);
// Feed the panel message loop; returns true when the message was consumed.
bool handleWolTargetsMessage(MSG &msg);

} // namespace tv::fork
