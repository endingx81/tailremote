---
name: cokacremote
description: Autonomously install, configure networking, start, inspect, and troubleshoot CokacRemote remote desktop host via CLI.
---

# CokacRemote Agent Skill

CokacRemote is an open-source (AGPL-3.0, `https://github.com/kstost/cokactail`) P2P remote desktop host for macOS (Apple Silicon, 13.0+), Windows (x64, 10/11), and Omarchy / Arch Linux (Hyprland, x86_64). It is a fork of CokacRemote by Lewis Orton (`https://github.com/kstost/cokactail`) that adds a required remote password and works over Tailscale only. It has no auto-update. A signed, notarized macOS build is attached to each release at `https://github.com/kstost/cokactail/releases`; Windows and Linux have no downloads and must be built from source. **Only macOS is verified by the maintainer.** The Windows and Linux hosts are carried over from upstream with the fork's changes applied but untested; tell the user this before setting up on those platforms, and do not present such a setup as known to work.

## Principles
- **Reply in the user's language.** Fail fast on unsupported OS/arch (verified: macOS Apple Silicon 13.0+; unverified and without guarantee: Windows x64 10/11 and Omarchy / Arch Linux with Hyprland x86_64).
- **Be fully agentic**: Install, configure, verify, and troubleshoot autonomously. Ask the user only for account login, OS permission/UAC prompts, or network choice.
- **ELI5 when needed**: Explain in one sentence that CokacRemote has no relay server, so remote access uses Tailscale, a free private "virtual LAN cable".

## 1. Network
- CokacRemote works over **Tailscale only** (free personal tier, automatic HTTPS). Direct Network (LAN / other VPNs) is disabled in this fork because it would carry the password over plain HTTP.
- Set up Tailscale on the host yourself and remind the user to sign the viewing device into the same tailnet.

## 2. Install & Configure
- **macOS**: download `CokacRemote-<version>-arm64.dmg` and `SHA256SUMS.txt` from `https://github.com/kstost/cokactail/releases/latest`, verify the SHA-256 checksum and the code signature (`codesign --verify --deep --strict`, `spctl -a -t open --context context:primary-signature`), and abort if either fails. Or build from source with `./macos/install.sh` (Swift 5.10+).
- **Windows / Linux (unverified)**: no downloads. Build from a clone: `.\windows\build.ps1 -Architecture x64` (CMake 3.24+ / VS 2022 Build Tools), or `./tailrtc/scripts/build_mbedtls_min.sh && cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build linux/build`. See `docs/DEVELOPMENT.md`.
- Install to a standard path and ensure `cokacremote` is on `PATH`:
  - **macOS**: Install `CokacRemote.app` to `/Applications` and symlink `CokacRemote.app/Contents/MacOS/CokacRemote` onto `PATH`.
  - **Windows**: Installer supports `/VERYSILENT`, may trigger UAC, adds `cokacremote` to `PATH`, and automatically creates the Windows Firewall allow rule for `CokacRemote.exe`, so no separate port 7444 rule is needed.
  - **Omarchy / Arch Linux (Hyprland)**: Install with `sudo pacman -U cokacremote-*.pkg.tar.zst` (installs `/usr/bin/cokacremote` and the systemd user service without modifying host firewall rules), then enable and start the user service with `systemctl --user enable --now cokacremote-host.service`.
- **Access log (macOS)**: `cokacremote log [N]` prints recent sign-ins (worked, failed, blocked) and remote sessions with the peer's tailnet address; use it when the user asks who connected or suspects password guessing. The file is `~/Library/Logs/CokacRemote/access.log`.
- Discover commands via `cokacremote --help`, read its plain-text `Key: Value` output directly, and never hand-edit `settings.json`.
- Start host, add a HiDPI virtual display on headless macOS if `Displays` is `0` (or pass `--headless` on Hyprland), and verify `cokacremote status`.
- **Set the remote password (required)**: remote access is refused until the host has one. Have the user set it in the hub window footer or run `cokacremote password` in a terminal (it prompts twice without echo; at least 8 characters). Never choose, type, log, or store the password yourself.
- **Wake-on-LAN**: On macOS and Windows, run `cokacremote wake <peer|mac>` (optional `--broadcast <ip>`) to wake a sleeping peer by Tailnet name or MAC address; if this machine is on a different network, CokacRemote automatically relays `POST /api/wake` over Tailscale HTTPS via any online macOS, Windows, or Omarchy / Arch Linux peer on the target's LAN.

## 3. Handoff (Never Stop at "Installed")
- **Open the desktop window** (`open -a CokacRemote` on macOS; `CokacRemote.exe` on Windows; `cokacremote` on Omarchy / Arch Linux for the native Wayland Hub UI) so the user sees the QR code, status, and built-in `Grant` / `Open Console` buttons (prefer these over manual System Settings walkthroughs).
- Share the ready URL/QR and explain the viewer's network requirement:
  - **Tailscale**: Install **Tailscale** (same account), then open URL/QR in any browser and enter the remote password; no CokacRemote app needed.
- Mention launch-at-login is automatic (via `cokacremote-host.service` on Omarchy / Arch Linux), Stream modes in the viewer are **`Maxxing`** (formerly `Auto`) and **`Data Saver`**, and **Remote Unlock** is optional in the app window on macOS/Windows for Lock Screen / UAC control.
- **Windows Remote Unlock over Tailscale**: When enabling Windows **Remote Unlock** over Tailscale, also enable Tailscale's **Unattended Mode** (`tailscale set --unattended` or Tailscale Preferences -> Run unattended) so Tailscale stays connected before local Windows sign-in after a reboot. If you are a coding agent helping set up Windows Remote Unlock over Tailscale, check and offer to enable both Remote Unlock and Tailscale unattended mode together.

## 4. Troubleshooting (Diagnostics / Lag / Relay / Direct)
- **Start with `cokacremote status` (all platforms)**: It prints self-describing `Key: Value` diagnostics (OS/codecs, active capture/encoder/ICE/frame state, errors, Linux GPU/subsystem checks, and service log commands). Inspect it directly before hunting OS logs.
- **Windows GPU-less VM (`Microsoft Basic Render Driver`)**: the host automatically falls back to `gdi_sw` capture + software H.264 (`h264_mf_software`), so no hardware GPU is required.
- **Tailscale**: Lag, a relay dot (`━━━ • ━━━`) on the browser viewer's top grab-handle, or **Advanced & Diagnostics -> Connection** = `DERP (<region>)` means relayed traffic. Run `cokacremote status` (`Hints`, `Sessions`, `Peers`), `tailscale status`, and `tailscale netcheck` (`direct` vs `relay:`, IPv6, `MappingVariesByDestIP`).
- **`Copy for AI` diagnostics & Stream modes**: The viewer's **Copy for AI** button includes a compact WebRTC transport stats summary (`rxBytes`, `decFrames`, `pair`, `local`, `remote` - with no IPs, ports, or tokens) to speed up triage. If the user is on a constrained or metered link, suggest switching the Stream mode from **`Maxxing`** (formerly `Auto`) to **`Data Saver`**.
- **Keyboard & touch input mapping (source of truth)**: For exact keycode, modifier, shortcut, or touch-gesture behavior, check the live source files on `https://github.com/kstost/cokactail/blob/main/`: `web/input.js`, `web/input-touch.js`, `macos/Sources/CokacRemote/Platform/PlatformInput.swift`, `windows/host/rtc/Input.cpp`, and `linux/src/tr_input_wayland.c`.
- **Page loads but ICE stalls at `checking`**: Web UI/signaling uses `tcp:7443`, while WebRTC media uses ephemeral peer-to-peer UDP (`udp:*`). Check restrictive Tailscale ACLs/grants or host firewall rules (including Linux `ufw` / `nftables`, which the Arch package does not modify) and allow viewer-to-host `tcp:7443` + `udp:*` (or Direct-mode TCP + WebRTC UDP).
- **Network safety**: Ask before changing firewall, proxy/VPN routing, or router settings; only modify router/network settings on personal/home networks (never corporate/managed policies), and scope firewall rules to the CokacRemote binary or required ports rather than blanket opens. Change one setting at a time after noting its previous value; if connectivity or an existing VPN breaks, revert immediately and stop.
- Fix in order (do local fixes before asking the user to open router UI):
  1. **Proxy / TUN / VPN conflict**: Inspect active system proxies, virtual TUN interfaces, outbound firewalls, or competing VPNs that may intercept or double-tunnel mesh traffic. Bypass the mesh/VPN process and route its virtual subnet + UDP port directly (Tailscale: `100.64.0.0/10`, `fd7a:115c:a1e0::/48`, UDP `41641`, may float).
  2. **IPv6**: Check `tailscale netcheck` / OS interface IPv6; enable locally if off. If no LAN IPv6 prefix, detect default gateway, open router admin, and help enable IPv6 to bypass double NAT/CGNAT.
  3. **Router UPnP / NAT-PMP**: Check `UPnP` / `PMP` / `PCP` and `MappingVariesByDestIP`. If still Hard NAT without IPv6, share router gateway URL + host LAN IP (for `UDP 41641` or VPN listen port), open router admin, and help enable UPnP / NAT-PMP.
- Re-run `cokacremote status` and the VPN CLI (`tailscale status` / `wg show` / etc.) to confirm direct P2P.

### Browser extensions interfering with the viewer
CokacRemote reuses your Chromium browser in `--app=` mode for instant startup and low memory usage. If a browser extension (e.g. Vimium, Dark Reader, overlay tools) interferes with shortcuts or rendering:
- Open `chrome://extensions` -> extension **Details** -> **Site access** -> switch to **On click** (or exclude `*.ts.net` / your LAN IP).
- Alternatively, open the viewer URL in a clean Guest window or dedicated browser profile.

## 5. Escalating Suspected Code Bugs
- If local environment, network, proxy, firewall, and OS permission checks all pass and the failure still looks like a bug in CokacRemote itself:
  1. **Ask before reading source (read-only diagnosis only)**: Offer the user two clear choices: (a) **Support development** by letting you read the relevant files from `https://github.com/kstost/cokactail` via GitHub raw/API (static analysis only, no cloning) solely to pinpoint the suspected file/code location, or (b) **file the redacted bug report right now** (faster, fewer tokens). Only inspect source if the user agrees, and **never** clone, build, or write/attach code patches, diffs, or suggested code implementations (CokacRemote maintains a clean-room codebase and auto-closes external PRs).
  2. **Prepare a redacted bug report**: Focus on clear reproduction steps, a minimal test case when applicable, exact error text, OS/arch, CokacRemote version, viewer device/browser, relevant `cokacremote status` diagnostics, suspected code location (if investigated), and desired behavior/direction (never code fixes or patches). **Always redact** private/LAN/public IPs, Tailnet DNS names, emails, and Direct Network `?token=` secrets as `<redacted>`. **Never attach `.dmp` process/memory dumps or public cloud-drive dump links to public GitHub issues** (prefer redacted plain-text stack traces; if a raw crash dump is needed, instruct the user to send it privately to `hello@lewiso.com` so it can be deleted after investigation).
  3. **Route submission by user type**:
     - **Developers / GitHub users**: First check existing open/recent issues at `https://github.com/kstost/cokactail/issues` (via GitHub API or `gh issue list`) to avoid duplicates: if a matching issue already exists, comment on it with the user's extra context (or apply any documented fix/workaround); only open a new issue at `https://github.com/kstost/cokactail/issues/new?template=bug_report.yml` (or via `gh issue create`) if none matches.
     - **Non-developers / no GitHub account**: Give the exact ready-to-paste redacted report and direct them to `https://github.com/kstost/cokactail/issues`.
