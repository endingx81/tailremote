# endingx81 fork notes

This fork tracks upstream tailremote. Fork-only features live in separate
modules; upstream files carry only the minimal connection points listed
below. When merging a new upstream release, reapply the modules and check
every connection point still exists and means the same thing.

## Fork behavior that must survive upstream merges

- Remote password is required (no unauthenticated remote access).
- Direct Network / LAN mode is disabled.
- Port 7443 is kept.
- Access log is kept.
- Auto-update uses the fork feed only (below). Never point the updater at
  the upstream feed: it would overwrite all fork changes.
- Manual Wake-on-LAN entries are stored on the client only (below).

## Module: manual Wake-on-LAN targets

Entries (name, address = hostname/DDNS/IP, port, MAC) are stored on the
client, never on the host, and are not shared between clients:

- Web viewer: browser `localStorage`, key `tailremote.wolTargets`
  (`web/fork-wol.js`).
- Windows panel: `%LOCALAPPDATA%\TailRemote\wol-targets.json` on the panel
  PC (`windows/host/fork/WolTargets.cpp`, load/save helpers). The panel
  main window lists the entries as cards in a WoL section below My
  Devices (same row design as peers, per-card Wake plus edit only --
  no delete button on the card, deletion lives in the editor window;
  the web list is the same, delete is in the edit form -- add and
  settings/help buttons in the section header); waking sends
  the magic packet directly from the panel PC. The editor window
  (`windows/panel/fork/WolTargetsPanel.{h,cpp}`) handles add/edit,
  this PC's WoL settings and help, and posts
  `kWolEntriesChangedMessage` / `kWolWakeDoneMessage` back to the panel
  so the cards refresh.
- Host API: `POST /api/wake-target` with `{address, port, mac}`. It only
  resolves the address (IPv4) and sends the magic packet 3 times; it
  stores nothing. There are deliberately no entry CRUD endpoints.
  This route is separate from the upstream peer-relay `POST /api/wake`,
  which is an open route for peer relay: `/api/wake-target` requires the
  existing remote-password session (or local panel access) and is refused
  in Direct Network mode. On every upstream merge, verify `/api/wake` is
  still the only open wake route and `/api/wake-target` stays behind auth.
- CLI: `tailremote wake <mac> --to <host> [--port <n>]` sends directly
  from the CLI PC.
- This PC's WoL settings (`windows/host/fork/WolSetup.{h,cpp}`, panel UI in
  `WolTargetsPanel.cpp`): reads wired adapters, WakeOnMagicPacket driver
  property, `powercfg /devicequery wake_armed`, and Fast Startup
  (HiberbootEnabled) without admin rights. "Turn WoL on/off" runs one
  elevated PowerShell helper (UAC for that action only) that sets
  WakeOnMagicPacket, `powercfg /deviceenablewake|devicedisablewake`, and
  HiberbootEnabled, writing per-step OK/FAIL lines the panel displays;
  state is re-read after applying. BIOS/UEFI WoL is help-text only.
- MAC input accepts colon, hyphen (Windows `ipconfig` form), plain
  12-digit, and Cisco dot formats everywhere a MAC is entered (panel,
  web viewer, CLI, host wake APIs), case-insensitive with surrounding
  whitespace ignored; mixed separators are rejected. The single parser
  is `wol::parseMac`/`normalizeMac` in `windows/host/WakeOnLAN.cpp`
  (canonical stored form is uppercase colon-separated), mirrored by
  `normalizeMac` in `web/fork-wol.js`; invalid-MAC errors use
  `wol::kInvalidMacMessage` (Korean, lists the accepted formats).
  Panel WoL inputs are vertically centered with the multiline
  `EM_SETRECT` formatting rectangle (`centerSingleLineEdit` in
  `WolTargetsPanel.cpp`): a single-line EDIT ignores the formatting
  rectangle top (measured: requested 5px stays 2px), so the inputs use
  `ES_MULTILINE` with Enter kept as the wake action and CR/LF stripped
  on save. The WoL window follows the panel design language (themed
  background/cards, rounded corners, Segoe UI, blue primary button),
  not the stock gray Win32 dialog style. WoL buttons are nearly square
  (corner radius 3, v2.5.17: section header Settings/Add, per-entry
  Wake/edit/delete, editor window buttons) and editor fields radius 4.
  Editor fields/buttons/cards are drawn antialiased with GDI+
  (`gdiplus` on the TailRemote link line) with the border stroke fully
  inside the field rect and controls inset 2px, so the 2px accent
  focus border has its own ring; plain GDI RoundRect centered on the
  edge looked broken at the corners when a field was selected.
- WoL setup fallback: when the driver does not register
  WakeOnMagicPacket under `Ndi\params` (Microsoft inbox driver), the
  CIM property query fails outright; `WolSetup` then writes the
  driver class registry key matched by adapter GUID, only
  Ndi-registered keywords counting as supported. Unregistered writes
  report WARN and the panel explains the official vendor driver is
  needed. Full apply results show in the scrollable settings box.
- Every wake sends the magic packet to both standard WoL UDP ports 7
  and 9 (v2.5.9): `wol::wolPorts(extraPort)` in
  `windows/host/WakeOnLAN.h` is the single port-list rule, used by the
  broadcast sender (`sendMagicPacket`, peer relay and LAN wake) and by
  manual entry direct send (`fork::sendWolTarget`, panel/web/CLI),
  which adds the entry port when it is neither 7 nor 9 (duplicates
  removed, max 3 ports). Help text explains router forwarding is per
  port (one external port to internal 9 is usually enough; port 7
  from outside needs a second rule; LAN/peer relay needs none).
- Manual entry ports are a list (v2.5.10): the ports field accepts
  comma-separated values (`40007, 40009`) parsed by
  `wol::parseWolPorts` (mirrored in `web/fork-wol.js`), and the send
  union is `wol::wolPorts(entryPorts)` = 7 + 9 + every entry port.
  Storage stays compatible both ways: old single numeric `port`
  entries load as a one-port list, new saves write `ports:[...]`
  plus legacy `port` (first). `/api/wake-target` accepts `ports`
  array, comma string, or legacy numeric `port`. WoL editor field
  controls are clipped with `SetWindowRgn` to the parent-painted
  rounded field shape so square control corners cannot cut the
  border arc.
- ipTIME-only entries (v2.5.18): the add/edit form chooses the wake
  method, general WoL or "ipTIME only" (router address, router login
  ID/password, target MAC). Verified ipTIME flow (A3003NS, captcha
  off): POST `/sess-bin/login_handler.cgi` with
  `init_status=1&captcha_on=0&captcha_file=&username=..&passwd=..` and
  Referer `/sess-bin/login_session.cgi`; the session comes from the
  response body's `setCookie('<SESSION>')` script, not a Set-Cookie
  header (the response defines `function setCookie(session_id)`
  first; `extractIptimeSession` searches for the quoted call,
  v2.5.19). Then GET the WOL list
  (`timepro.cgi?tmenu=iframe&smenu=expertconfwollist`, cookie
  `efm_session_id=<SESSION>`) to confirm the hyphen MAC is registered,
  and POST `tmenu=iframe&smenu=expertconfwollist&nomore=0&
  wakeupchk=<hyphen MAC>&act=wake` with the same cookie/Referer. The
  router sends the magic packet inside its LAN (no port forwarding),
  but the login code must run where the router admin page is
  reachable: the panel does it natively from the panel PC, the web
  viewer asks the connected host (`POST /api/wake-target` with
  `{mode:"iptime",address,user,password,mac}`, same auth rules; the
  password is used for that one login and never stored or logged by
  the host) because a browser cannot do it (CORS/mixed content).
  Storage stays client-only: panel `wol-targets.json` keeps
  `mode:"iptime"`, `routerUser`, and `routerPasswordDpapi` (DPAPI
  blob, base64; undecryptable entries are kept without a password so
  they are not lost), web localStorage keeps the password plaintext
  with a form warning. Core code is `sendWolViaIptime` plus pure
  helpers in `WolTargets.{h,cpp}` (WinHTTP, no proxy, redirects off);
  `test_wake_on_lan` covers the forms/session/captcha/DPAPI and the
  full flow against a mock router. Panel card subtitle for ipTIME
  entries comes from `WolPanelEntry::subtitle` (PanelDraw hook).
- Help text lives in the panel module (ko/en) and in the web viewer via
  `wolTarget.help` / `wolTarget.helpBody` i18n strings (`web/fork-wol.js`
  toggle section).

Connection points in upstream files:

- `windows/CMakeLists.txt`: `host/fork/WolTargets.cpp` +
  `host/fork/WolSetup.cpp` in the `host`
  library sources (host also links `iphlpapi shell32` for the setup
  module); `panel/fork/WolTargetsPanel.cpp` in the `TailRemote`
  executable sources.
- `windows/host/HostRoutes.cpp`: include + one
  `fork::registerWolTargetRoute(srv, isDirect, local)` call.
- `windows/host/cli/Cli.cpp`: include, help line, `--to`/`--port` parsing
  and the direct-send branch in `runWake`.
- `windows/panel/PanelInternal.h`: `FooterWol = 36` (section add button)
  and `WolManage = 37` (settings/help) control ids.
- `windows/panel/PanelState.h`: include + WoL section geometry/hit-test
  declarations and entry/hover state.
- `windows/panel/PanelLayout.cpp`: WoL section geometry below My
  Devices (title row, card, entry rows, header buttons), section
  height in `totalContentHeight`/`fitWindowHeight`, entry refresh in
  `render`, plus the footer update text label next to the update icon
  (icon alone was too easy to miss).
- `windows/panel/PanelDraw.cpp`: WoL card background, `drawWolSection`
  (title, header buttons, entry cards), update icon + text label.
- `windows/panel/PanelActions.cpp`: include + `FooterWol`/`WolManage`
  cases opening the module editor window.
- `windows/panel/Panel.cpp`: include, tab order entries, WoL card
  mouse handling, one `tv::fork::handleWolTargetsMessage(msg)` call in
  the message loop. Hit-test note: only share-card controls are
  clipped to the share card in `hitControl`; clipping every scrollable
  control below the card (the v2.5.6 bug) draws the WoL button but
  makes it unclickable.
- `windows/panel/PanelMessages.cpp`: include + WoL wake-done /
  entries-changed message handling.
- `web/index.html`: toolbar WoL button (`#wolButton`).
- `web/panels.js`: import + button wiring to `renderWolTargets`.
- `web/i18n.js` / `web/i18n/ko.json`: `wolTarget.*` strings. After editing
  any locale pack, recompute `I18N_VERSION` in `web/i18n.js` (algorithm in
  `scripts/minify-web.py`).
- `windows/tests/test_wake_on_lan.cpp`: fork target validation/send tests.

## Module: per-target resolution memory

The viewer remembers the host resolution last set for each target
computer + display on the CONNECTING computer only and re-applies it
on the next connection (`web/fork-resolution.js`, localStorage key
`tailremote.fork.resolutions`). The preference belongs to the client
(it is chosen for the client's own screen), so entries are keyed by
client id + target `location.host` + display id: one client keeps a
separate entry per target, and another client keeps its own entries
in its own browser storage. The target host stores nothing; it only
serves the viewer code, so a target still running a version without
this module cannot offer the feature until it is updated once. A
viewer shell hosted elsewhere (e.g. ai-open.kr) cannot remove that
dependency today: the host auth layer requires same-origin `Origin`
on every non-GET request and sends no CORS headers, so a
cross-origin page cannot even log in, and relaxing that would itself
require a host update plus a wider auth surface. Entries also carry
`virtual`/`last` aliases so a display whose id changed between
connections still matches, and pre-client-key entries still load. Connection points:
`web/display-mode.js` saves on a successful mode change and on
virtual-display creation, and clears on restore; `web/panels.js` and
`web/app.js` save on virtual-display creation; `web/app.js`
`selectDisplay` applies the saved mode before connecting (saved wins
over virtual-display viewer matching; host rejection keeps the
current mode) and verifies a few seconds after connecting that the
host idle mode-restore did not revert it during a slow reconnect,
re-applying if it did. The verification repeats every 2s (up to 30s)
until the saved mode matches while a session is connected: one check
is not enough because the host idle restore (~3s with no sessions)
can fire after an early matching check, or again after a re-apply
that happened before the new session registered
(`resolutionVerifyDecision` in `web/fork-resolution.js`).
Tests: `tests/fork-resolution.test.mjs`.

## Module: per-target display size mode memory

The viewer display size mode (fit / actual pixels) is remembered per
target computer + display on this client only (`web/fork-view.js`,
localStorage key `tailremote.fork.views`, same client id + target
host + display id + `virtual`/`last` alias shape as resolution
memory, stored on the connecting computer only). Upstream already
saved the mode per display id in the display prefs; the fork entry
wins on restore and the upstream value is migrated into it, so the
mode survives a changed display id. Connection points:
`web/panels.js` saves on mode change, `web/app.js` `selectDisplay`
restores. Tests: `tests/fork-view.test.mjs`.

## Module: host speaker mute while audio streams

While a session streams host audio to the viewer, the host PC's own
speakers are silenced (`windows/host/fork/HostAudioMute.{h,cpp}`).
WASAPI loopback taps the mix before the endpoint mute stage, so
muting the endpoints does not affect the captured stream; the master
volume level is a different stage and is never touched. The viewer
toggle is "Host PC sound" in the stream panel (`prefs.hostMute`,
default true = host muted), sent as `hostMute` in the offer, the
audio renegotiation, and live `/stream` updates.

- Refcounted across sessions: the first audio session snapshots every
  active render endpoint's mute state, persists it to
  `%LOCALAPPDATA%\TailRemote\host-mute-restore.txt` BEFORE muting,
  then mutes all endpoints; the last session to end (disconnect,
  audio off, or destruction) restores the snapshot and deletes the
  file. A host crash while muted is undone on the next acquire from
  the persisted records.
- An endpoint that appears or becomes default mid-session is muted
  too (`fork::refreshHostMute()` from the loopback default-device
  watcher) and joins the restore set with its pre-mute state.
- External volume changes are watched per endpoint
  (`IAudioEndpointVolumeCallback`): Windows unmutes the endpoint
  when the volume keys or mixer slider are used, so the callback
  re-mutes synchronously on its cached endpoint interface, inside
  the notification itself. Routing that through the controller
  (lock + re-enumerate + mute) leaked a faint crackle (v2.5.15);
  the synchronous re-mute lands before the queued audio reaches
  the DAC. The watcher is armed before the initial mute, and
  `Session::syncAudioLocked` applies the host mute before starting
  loopback capture. Our own mute/restore calls carry a private
  event-context GUID and are ignored by the callback; watching
  stops before the restore.
- Tests: `windows/tests/test_host_mute.cpp` (fake backend: refcount,
  restore mix, mid-session device, stale crash records, failure).

Connection points in upstream files:

- `windows/CMakeLists.txt`: `host/fork/HostAudioMute.cpp` in the
  `host` library sources; `test_host_mute` test target.
- `windows/host/rtc/Session.h`: include, `hostMute` parameter on
  `answer`, `setHostMute`, lease/state members.
- `windows/host/rtc/Session.cpp`: lease follows `syncAudioLocked`,
  released in `closeSession` and the destructor.
- `windows/host/rtc/Loopback.cpp`: include + one
  `fork::refreshHostMute()` call on default-device change.
- `windows/host/HostSessionRoutes.cpp`: parse `hostMute` in the
  offer, audio renegotiation, and stream options.
- `web/app.js`: `hostMute` pref default/normalization + audio
  renegotiation payload. `web/session.js`: offer payload.
  `web/panels.js`: `setHostMute` live update. `web/panel-stream.js`:
  the toggle. `web/i18n.js` / `web/i18n/ko.json`: `panel.hostSound*`
  strings (recompute `I18N_VERSION` after locale edits).

## Module: fork update feed

Auto-update behaves exactly like upstream (automatic checks via
`checkIfStale`, update notice, one-click install; no silent install).
Only the feed address differs:

- `windows/host/updater/Updater.h`: `kManifestUrl` =
  `https://ai-open.kr/programs/tailremote-latest.json`.
- The feed is upstream-format `latest.json` (version, notes,
  notesI18n.ko, platforms.windows-x64 / windows-x64-setup with
  version/urls/sha256) generated by `scripts/fork/generate-feed.py`.
- `windows/release.ps1` runs the generator after packaging and writes
  `tailremote-latest.json` next to the artifacts. Every fork release must
  upload that file together with the setup exe and portable zip, or
  installed forks will keep seeing the previous version.
- The virtual-display driver manifest merge also reads `kManifestUrl`;
  the fork feed carries no `drivers` section, so the pinned driver spec
  stays in effect (same as when updates were disabled).

## Release checklist (fork)

1. Bump version in `windows/CMakeLists.txt`, `windows/build.ps1`,
   `windows/release.ps1` defaults and add a `CHANGELOG.md` section
   (`## vX.Y.Z-fork (endingx81 fork, YYYY-MM-DD)`).
2. Build with unit tests, run ctest.
3. Package with `windows/release.ps1 -OutputDir .` (setup + zip +
   `tailremote-latest.json` in the project root, latest version only).
4. Upload setup, zip and `tailremote-latest.json` to ai-open.kr/programs,
   update the programs card and `versions.json`, remove old-version
   files, `chmod 644`, verify live size and SHA-256.
5. Commit and push; GitHub release assets are not part of the fork flow
   (distribution is ai-open.kr/programs).
