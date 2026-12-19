# Development, Packaging & Testing

This document covers building CokacRemote from source, signing/notarizing macOS releases, and running end-to-end tests.

---

## Build from Source

### macOS
Requires Xcode Command Line Tools (Swift 5.10+) on Apple Silicon (macOS 13.0+):

```sh
./macos/install.sh
open ~/Applications/CokacRemote.app
```

This builds `CokacRemote.app`, installs it to `~/Applications/CokacRemote.app`, and symlinks the CLI to `/opt/homebrew/bin/cokacremote`.

Settings are persisted in `~/Library/Application Support/CokacRemote/settings.json`.

### Windows
Requires CMake 3.24+ and Visual Studio 2022 Build Tools. See [windows/README.md](../windows/README.md) for full Windows setup and build instructions:

```powershell
.\windows\build.ps1 -Architecture x64
```

### Omarchy / Arch Linux
Requires CMake, Ninja, GCC, `wayland`, `wayland-protocols`, `libpipewire`, `wl-clipboard`, and `curl`:

```sh
./tailrtc/scripts/build_mbedtls_min.sh
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
ctest --test-dir linux/build --output-on-failure
```

### Slim WebRTC Source Build (macOS Benchmark / Receiver Harness Only)
Production macOS, Windows, and Linux builds use the in-tree C `tailrtc/` engine. If you want to run the macOS head-to-head `MediaTransport` benchmark against libwebrtc M158 as a reference receiver:

```sh
# macOS: build slim WebRTC.xcframework for the reference receiver / benchmark harness
./scripts/webrtc/build-macos.sh
COKACREMOTE_WEBRTC_LOCAL_PATH=/path/to/WebRTC.xcframework swift test --package-path macos
```

---

## Releasing (macOS)

A release is a signed, notarized DMG built from a commit and tagged. It needs a `Developer ID Application` certificate in the keychain and an Apple ID with an app-specific password for notarization.

```sh
# 1. Raise the version (both keys) in macos/Packaging/Info.plist and commit.
# 2. On a Mac, in a clean checkout of that commit:
scripts/make-dmg.sh
```

`scripts/make-dmg.sh` checks that the tree is committed and the version is new, finds the certificate, sets up the notarization profile the first time (it asks for the Apple ID and stores the credentials in the keychain; the choice is remembered in the git-ignored `scripts/signing.env`), runs the tests, then builds, signs, notarizes and staples through `macos/release.sh`. It verifies that the license files are inside the app, writes `SHA256SUMS.txt` and release notes to `macos/dist/`, and tags the commit `cokacremote-v<version>`.

It does not push or publish. It ends by printing the two commands that do: pushing the commit with its tag, and creating the GitHub release with the DMG attached. Because the program is under AGPL-3.0, publish the tag together with the binary: the tag is the binary's source.

Options: `SKIP_TESTS=1`, `ALLOW_SAME_VERSION=1` (rebuild an already tagged version from its commit), `ALLOW_DIRTY=1` (trial build with uncommitted changes, never tagged), `NO_TAG=1`.

---

## End-to-End Tests

With a virtual display active on macOS, run the visual input fixture on the host:

```sh
swift tests/e2e/input-fixture.swift
```

On the viewer machine (Chrome + Node.js 22+):

```sh
HEADED=1 node tests/e2e/viewer.mjs "$HOST_URL/display/virtual" --fixture
```
