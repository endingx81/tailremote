# CokacRemote

A peer-to-peer remote desktop host, developed and used on **macOS**. You open the host's address in a browser on another device of your Tailscale network, enter the host's password, and control the desktop.

CokacRemote is a modified version of **[TailRemote](https://github.com/LewisOrton/tailremote)** by Lewis Orton, modified starting 19 December 2026 and distributed under the same license (AGPL-3.0); see [NOTICE.md](NOTICE.md). It is not the official TailRemote and is not endorsed by its author. The media engine (TailRTC), HTTP server (TailHTTP) and native hosts are upstream work; see the [changelog](CHANGELOG.md) for the upstream history this fork is based on (v2.3.1).

## What this fork changes

- **A remote password is required.** Every remote connection must enter a password set on the host before it can see the screen, send input, use the clipboard or transfer files. Until one is set, remote access is refused. Details and limits are in [SECURITY.md](SECURITY.md).
- **An access log on macOS.** Sign-ins that worked or failed, and remote sessions starting and ending, are recorded on the host in `~/Library/Logs/CokacRemote/access.log`. It never contains passwords or anything shown or typed.
- **Tailscale only.** Direct Network (LAN / other VPN) mode is disabled, because it would carry the password over plain HTTP.
- **No auto-update.** The hosts never contact an update server. New versions are published as [releases](https://github.com/kstost/cokactail/releases) of this repository.
- **Locale packs are served by the host** instead of a CDN.
- **Renamed** (app, command `cokacremote`, bundle identifier `com.cokacdir.cokacremote`) so it does not collide with, or pass for, the original.

Upstream's native iOS, Android and Steam apps are not expected to work with this fork, since they do not know the password step. Use a browser.

For macOS there is also **[CokacRemote Viewer](https://github.com/kstost/cokactail-viewer)**, a small separate app that opens the host's web viewer in its own window and sends every key, including system shortcuts, to the remote desktop.

## Download

A signed and notarized macOS build (Apple Silicon, macOS 13 or later) is attached to each [release](https://github.com/kstost/cokactail/releases). Open the DMG, drag CokacRemote to Applications, and continue with [Use](#use). Each release names the git tag it was built from; that tag is its source code.

There are no Windows or Linux downloads.

## Build

```sh
# macOS (Swift 5.10+ / Xcode Command Line Tools)
./macos/install.sh
open ~/Applications/CokacRemote.app

# Windows (CMake 3.24+ / Visual Studio 2022 Build Tools) - not verified, see "Platform support"
.\windows\build.ps1 -Architecture x64

# Omarchy / Arch Linux (CMake + Ninja + Wayland + PipeWire) - not verified, see "Platform support"
./tailrtc/scripts/build_mbedtls_min.sh
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
```

See [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) for signing and tests.

## Use

1. Install [Tailscale](https://tailscale.com) on the host and on the device you will connect from, signed in to the same tailnet.
2. Start CokacRemote on the host and set the remote password: use the control in the footer of the hub window, or run `cokacremote password`.
3. Open the address shown in the hub window (`https://<host>.<tailnet>.ts.net:7443`) in a browser on the other device and enter the password.

```sh
cokacremote start      # Start the host and print its address (Omarchy: cokacremote up)
cokacremote password   # Set or change the remote password
cokacremote log        # Show recent sign-ins and remote sessions (macOS)
cokacremote status     # Address, displays, permissions, sessions and peers
cokacremote stop       # Stop the host
```

## Platform support

| Platform | Status |
|---|---|
| **macOS** (Apple Silicon, 13.0+) | Supported. This is the only platform the maintainer builds, runs and checks. |
| **Windows** (x64, 10/11) | Not verified. No guarantee that it builds or works. |
| **Omarchy / Arch Linux** (Hyprland) | Not verified on a real desktop. No guarantee that it works. |

TailRemote, the project this is forked from, supports all three platforms, and the Windows and Linux sources are still here with this fork's changes (the password requirement, the rename and the rest) applied to them. Those changes were written without running the result on Windows at all, and on Linux only through the automated tests and a host started in a test environment, never on an actual Hyprland desktop. Problems there are expected rather than surprising, including in the password check itself, so do not rely on a Windows or Linux build for anything that matters until you have tested it yourself. Reports and fixes are welcome.

## License

[AGPL-3.0](LICENSE). Third-party notices are in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md). If you run a modified version that others connect to, section 13 of the license requires you to offer them its source; the connection screen links to this repository for that purpose, so change that link if you fork this in turn.
