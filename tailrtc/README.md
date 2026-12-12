# TailRTC

**TailRTC** is an independent, pure C11 WebRTC host engine created by [Lewis Orton](https://lewiso.com/about) for [TailRemote](https://tailremote.com) to stream a macOS, Windows, or Omarchy / Arch Linux desktop directly to standard browsers (Chrome, Safari, Firefox). It is not a general-purpose WebRTC SDK.

## Feature Set Comparison

| Capability | Stock `libwebrtc` (`WebRTC.framework`) | `TailRTC` (Pure C11 Host Engine) |
|---|---|---|
| Standard browser interop (Chrome / Safari / Firefox) | Yes | **Yes** (SDP BUNDLE, dual-stack IPv4/IPv6 ICE/STUN, DTLS 1.2 + `use_srtp`, SRTP/SRTCP, RTP/RTCP, SCTP/DCEP) |
| Hardware H.264 / HEVC video **send** (`VideoToolbox` / WMF / NVENC / VA-API) | Through C++ / Obj-C wrapper layers | **Direct zero-copy into pre-allocated 1024-slot C11 slab ring** |
| Weak-network repair & congestion control | Yes (NACK, RTX, PLI/FIR, TWCC/GCC, Pacer) | **Yes** (RFC 4585 NACK, RFC 4588 RTX, PLI/FIR, pure C11 TWCC/GCC Trendline BWE, token-bucket pacer) |
| System audio **send** (Opus) | Yes (`libopus`) | **Yes** (`AudioToolbox` on macOS, zero-dependency `TailOpus` on Windows & Linux + 64-slot priority audio ring) |
| Reliable ordered DataChannel (`input` / clipboard) | Yes (`dcSCTP` + Abseil, C++20) | **Yes** (pure C11 SCTP-over-DTLS + RFC 8832 DCEP, up to 262 KiB fragmented messages, CRC-32C, SACK/fast-rtx/T3) |
| Tailscale-only transport enforcement | Application-level SDP filtering | **C engine enforced** (`100.64.0.0/10`, `::ffff:100.64.0.0/106`, `fd7a:115c:a1e0::/48`) |
| Video/audio **receive**, SW codecs (VP8/VP9/AV1), NetEq, AEC3 | Yes (multi-MB) | **No** (a remote desktop host does not decode remote video or cancel mic echo) |
| Multi-party SFU/MCU, Simulcast/SVC, TURN relay | Yes | **No** (point-to-point over Tailscale / LAN) |
| Native footprint | **~12 MB** (stock `WebRTC.framework`) | **~325 KB** minimal Mbed TLS 3.6.4 (or system OpenSSL 3 on Linux) + ~176 KB `CTailRTC`; **~500 KB** signed macOS `.dmg` & Windows `setup.exe`, **~281 KB** Arch `.pkg.tar.zst` |

## Architecture & Module Map

```text
tailrtc/
├── include/tailrtc.h        # Minimal portable C11 ABI (macOS Swift, Windows C++, & Linux C11)
├── src/
│   ├── tailrtc.c            # Dual-stack UDP I/O thread, packet demux, pacing, NACK/RTX, renegotiation
│   ├── sdp.c                # Multi-m-section BUNDLE SDP offer parser & answer generator (RFC 8843)
│   ├── ice_stun.c           # Host ICE & STUN Binding (RFC 5389 IPv4/IPv6 XOR-MAPPED-ADDRESS, HMAC)
│   ├── dtls.c               # Mbed TLS 3.6.x DTLS 1.2 + RFC 5764 use_srtp exporter + WANT_WRITE buffer
│   ├── srtp_wrap.c          # Pure C11 RFC 3711 SRTP/SRTCP (AES-128-CTR + HMAC-SHA1 via Mbed TLS)
│   ├── rtp_rtcp.c           # RFC 6184 H.264, RFC 7798 HEVC, RFC 4588 RTX, RFC 8285 playout-delay/TWCC, RTCP SR/NACK/PLI
│   ├── bwe.c                # Pure C11 TWCC feedback parser + Trendline GCC bandwidth estimator
│   ├── sctp.c               # Pure C11 SCTP-over-DTLS (RFC 4960/9260) + DCEP (RFC 8832)
│   └── slab.c               # Pre-allocated 4-byte-aligned 1024-slot lock-free SPSC TX slab ring
└── tests/                   # 8 standalone C11 unit & adversarial tests (ASan + UBSan + Release)
```

## Release Benchmark vs. `WebRTC M158`

Measured on Apple M3 Pro (`swift test -c release`), running a high-entropy desktop workload (`1440p60` and `4K60 HEVC`) from both Google `libwebrtc M158` and `TailRTC` into the same black-box `libwebrtc M158` receiver through a seeded local UDP network-impairment proxy:

| Scenario | `libwebrtc M158` | `TailRTC` (Pure C11) |
|---|---:|---:|
| `1440p60` HEVC Clean LAN (180 frames, 60 fps) | 61.2 fps (7 drops), steady p50/p95/p99 14.3 / 21.4 / 22.3 ms (full p99 176.4 ms), CPU 40.4% | **59.9 fps (180/180, 0 drops)**, steady **11.5 / 16.5 / 17.1 ms** (full p99 **25.9 ms, -85%**), CPU **38.6%** |
| `1440p60` H.264 Clean LAN (180 frames, 60 fps) | Stalled at low initial bitrate (0.5 fps, 239 drops) | **60.0 fps (180/180, 0 drops)**, steady p50/p95/p99 **17.4 / 18.7 / 19.8 ms** (full p99 **21.2 ms**), CPU **35.0%** |
| `4K60` HEVC Clean LAN (150 frames, 60 fps) | 59.6 fps (11 drops), steady p99 38.3 ms (full p99 151.2 ms), CPU 52.2% | **60.0 fps (150/150, 0 drops)**, steady p50/p95/p99 **18.0 / 21.2 / 22.1 ms** (full p99 **23.9 ms, -84%**), CPU **45.3% (-13%)** |
| `1440p60` 3% Loss + 80 ms RTT + Keyframe Burst (H.264) | Stalled (4.8 fps, 1.7 Mbps) | **38.2–41.0 fps, 12.5 Mbps, 0 queue drops** |
| `1440p60` 20 -> 4 -> 15 Mbps Step (H.264, 20 ms RTT) | 4.6 / 1.3 / 0.7 Mbps, 2,930 queue drops, p50/p95 98.0 / 1,723.4 ms | **7.7 / 2.0 / 13.0 Mbps, 139 queue drops (-95%), p50/p95 42.8 / 121–132 ms (-92% p95)** |
| 79.8 KiB DataChannel ordered delivery | 27.0 ms (`dcSCTP`) | **24.9 ms** (pure C11 SCTP) |
| Late audio renegotiation (Opus 440/660 Hz) | Exact Goertzel match | **Exact Goertzel match** (native `AudioToolbox`) |
| Sequential (3x) + Concurrent (2x) lifecycle | Pass | **Pass** |

## Building & Testing

Requires CMake 3.16+. Either build the minimal macOS 13.0 Mbed TLS 3.6.4 subset automatically (`./tailrtc/scripts/build_mbedtls_min.sh`) or fall back to Homebrew (`brew install mbedtls@3`):

```bash
# Debug + ASan + UBSan (-Wall -Wextra -Werror)
cmake -S tailrtc -B /tmp/tailrtc-dbg -DCMAKE_BUILD_TYPE=Debug -DTAILRTC_ENABLE_SANITIZERS=ON
cmake --build /tmp/tailrtc-dbg -j
for t in test_sdp test_stun test_rtp_packetizer test_dtls_srtp test_bwe test_sctp test_session; do
  UBSAN_OPTIONS=halt_on_error=1 "/tmp/tailrtc-dbg/$t"
done

# Release (-DNDEBUG -Wall -Wextra -Werror)
cmake -S tailrtc -B /tmp/tailrtc-rel -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/tailrtc-rel -j
for t in test_sdp test_stun test_rtp_packetizer test_dtls_srtp test_bwe test_sctp test_session; do
  "/tmp/tailrtc-rel/$t"
done
```

---

<sub>
Licensed under <a href="../LICENSE">AGPL-3.0</a> · Part of <a href="https://tailremote.com">TailRemote</a><br />
Built by <a href="https://lewiso.com/about">Lewis Orton</a>
</sub>
