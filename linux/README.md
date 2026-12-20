# Linux host

Native C11 Wayland host with PipeWire audio, Wayland/portal capture and input, hardware HEVC/H.264 encoding (NVENC, VA-API, and x264/OpenH264 software fallback), native Wayland Hub UI, clipboard sync (`wl-clipboard`), sleep inhibit, Wake-on-LAN, and in-app updates.

## Install

- **Arch Linux / Omarchy (x86_64):**
  ```sh
  sudo pacman -U tailremote-*.pkg.tar.zst
  systemctl --user enable --now tailremote-host.service
  ```
- **Ubuntu 24.04+ / Debian (amd64 / arm64):**
  ```sh
  sudo apt install ./tailremote*amd64.deb   # or tailremote*arm64.deb
  systemctl --user enable --now tailremote-host.service
  ```

Enable HTTPS Certificates in your [Tailscale Admin Console](https://login.tailscale.com/admin/dns) (or switch TailRemote to **LAN / VPN** mode), then run `tailremote status` or open the Hub UI (`tailremote`) to connect.

## Support Matrix

### Tested & Supported

These environments are actively tested on real hardware and receive full bugfix support:

| Environment | Packaging | Capture & Input | Audio | Virtual Display | Hardware Video |
| :--- | :--- | :--- | :---: | :--- | :--- |
| **Hyprland** (Omarchy / Arch) | `.pkg.tar.zst` | Native Wayland / wlroots | Yes (PipeWire) | Yes (`--headless` + Match Screen) | NVENC / VA-API (Intel & AMD) / SW |
| **Sway** (Arch / Ubuntu / Debian) | `.pkg.tar.zst` / `.deb` | Native Wayland / wlroots | Yes (PipeWire) | Yes (`swaymsg` + Match Screen) | NVENC / VA-API / SW |
| **GNOME Wayland** (Ubuntu 24.04+ / Arch) | `.deb` / `.pkg.tar.zst` | `xdg-desktop-portal` + PipeWire | Yes (PipeWire) | Yes (Portal `VIRTUAL` + Match Screen) | NVENC / VA-API / SW |
| **KDE Plasma 6 Wayland** (Arch / Ubuntu / Debian) | `.pkg.tar.zst` / `.deb` | `xdg-desktop-portal` + PipeWire | Yes (PipeWire) | Plasma 6.5+ (Match Screen on 6.8+) | NVENC / VA-API / SW |

*GNOME and KDE show a one-time system permission dialog on first connect (and on first virtual display creation) and remember approval automatically afterward; an active unlocked session is required on GNOME. Display wake (DPMS) works on Hyprland and Sway; sleep inhibit works across all supported Wayland sessions.*

### Best-Effort

May work via standard Wayland protocols, without per-compositor guarantees:

- **Linux ARM64** (prebuilt `arm64.deb` is built and contract-tested in CI on `ubuntu-24.04-arm`, though real-hardware desktop/GPU validation is currently focused on x86_64).
- Other Wayland compositors implementing `xdg-desktop-portal` (`ScreenCast` + `RemoteDesktop`) + PipeWire, or standard `wlroots` screencopy / virtual-pointer / virtual-keyboard protocols (e.g. Niri, River, COSMIC).
- Other Linux distributions (e.g. Fedora, NixOS, openSUSE) built from source with CMake + Ninja.

### Not Supported

- **X11 sessions** (Wayland only).
- Legacy distributions without PipeWire and `xdg-desktop-portal`.

## Requesting New Distros or Compositors

To keep issues organized, please upvote or comment on the pinned **[Linux Support Tracking Issue (#1)](https://github.com/LewisOrton/tailremote/issues/1)** for additional distributions, package formats (`.rpm`, Nix, Flatpak), Wayland compositors, or architectures. Open a separate issue only for concrete bugs on **Tested & Supported** setups above.

## Build from source

Requires CMake 3.20+, Ninja, pkg-config, a C11 compiler, Wayland development headers (`wayland-protocols`), and OpenSSL (`libssl-dev` / `openssl`). Install PipeWire (`libpipewire-0.3-dev`) for audio/portal capture and `libsystemd` (`libsystemd-dev`) for `xdg-desktop-portal` support (`libxkbcommon` and `wl-clipboard` are runtime dependencies):

```sh
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
```

Run the C contract test suite with:

```sh
ctest --test-dir linux/build --output-on-failure
```
