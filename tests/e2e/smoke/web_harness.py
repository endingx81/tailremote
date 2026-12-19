"""Chrome launcher, diagnostics collector, and mock HTTP handler for web_smoke.py."""

from __future__ import annotations

import http.server
import json
import os
import platform
import shutil
import subprocess
import threading
import time
import urllib.parse
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

EXTENSION_PREFIXES = ("chrome-extension://", "moz-extension://")

MOCK_STATUS: dict[str, Any] = {
    "name": "smoke-host",
    "platform": "darwin",
    "screenRecording": True,
    "accessibility": True,
    "virtualDisplays": True,
    "sameDevice": False,
    "displays": [],
    "language": "en",
    "update": None,
}


def find_chrome() -> str:
    candidates: list[str] = []
    env_chrome = os.environ.get("CHROME")
    if env_chrome:
        candidates.append(env_chrome)

    system = platform.system()
    if system == "Darwin":
        candidates.extend([
            "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
            "/Applications/Google Chrome Canary.app/Contents/MacOS/Google Chrome Canary",
            "/Applications/Chromium.app/Contents/MacOS/Chromium",
            "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
        ])
    elif system == "Windows":
        for root in (
            os.environ.get("PROGRAMFILES", r"C:\Program Files"),
            os.environ.get("PROGRAMFILES(X86)", r"C:\Program Files (x86)"),
            os.environ.get("LOCALAPPDATA", ""),
        ):
            if not root:
                continue
            candidates.append(os.path.join(root, "Google", "Chrome", "Application", "chrome.exe"))
            candidates.append(os.path.join(root, "Microsoft", "Edge", "Application", "msedge.exe"))
    else:
        for name in ("google-chrome", "google-chrome-stable", "chromium", "chromium-browser"):
            found = shutil.which(name)
            if found:
                candidates.append(found)

    for path in candidates:
        if path and os.path.isfile(path):
            return path
    raise FileNotFoundError("Could not locate Chrome/Chromium executable. Set CHROME env var.")


def _tail_stderr(stderr_file: Path, max_lines: int = 20) -> str:
    try:
        lines = stderr_file.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return ""
    tail = "\n".join(lines[-max_lines:]).strip()
    return f"\nChrome stderr:\n{tail}" if tail else ""


def launch_chrome(chrome_path: str, profile_dir: Path) -> tuple[subprocess.Popen[bytes], str]:
    flags = [
        chrome_path,
        "--headless=new",
        "--disable-extensions",
        "--no-first-run",
        "--no-default-browser-check",
        f"--user-data-dir={profile_dir}",
        "--remote-debugging-port=0",
        "--lang=en-US",
        "--window-size=1280,900",
    ]
    if platform.system() == "Linux":
        flags.extend(["--no-sandbox", "--disable-dev-shm-usage", "--disable-gpu"])
    flags.append("about:blank")

    stderr_file = profile_dir / "chrome-stderr.log"
    with stderr_file.open("wb") as stderr_handle:
        proc = subprocess.Popen(
            flags,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=stderr_handle,
        )
    port_file = profile_dir / "DevToolsActivePort"
    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(
                f"Chrome exited unexpectedly with code {proc.returncode}{_tail_stderr(stderr_file)}"
            )
        if port_file.is_file():
            try:
                lines = port_file.read_text(encoding="utf-8").strip().splitlines()
                if len(lines) >= 2 and lines[0].isdigit():
                    return proc, f"ws://127.0.0.1:{lines[0]}{lines[1]}"
            except OSError:
                pass
        time.sleep(0.05)

    proc.terminate()
    raise TimeoutError(f"Timed out waiting for Chrome DevToolsActivePort{_tail_stderr(stderr_file)}")


def _is_extension_url(url: str | None) -> bool:
    return bool(url) and any(url.startswith(p) for p in EXTENSION_PREFIXES)


def _stack_has_extension(stack: dict[str, Any] | None) -> bool:
    while stack:
        for frame in stack.get("callFrames") or []:
            if _is_extension_url(frame.get("url")):
                return True
        stack = stack.get("parent")
    return False


@dataclass
class Diagnostics:
    console_errors: list[str] = field(default_factory=list)
    page_errors: list[str] = field(default_factory=list)
    http_errors: list[str] = field(default_factory=list)
    lock: threading.Lock = field(default_factory=threading.Lock)

    def handle_event(self, method: str, params: dict[str, Any]) -> None:
        if method == "Runtime.exceptionThrown":
            details = params.get("exceptionDetails") or {}
            if _is_extension_url(details.get("url")) or _stack_has_extension(details.get("stackTrace")):
                return
            text = (details.get("exception") or {}).get("description") or details.get("text") or "Uncaught exception"
            with self.lock:
                self.page_errors.append(str(text).splitlines()[0][:240])
        elif method == "Runtime.consoleAPICalled":
            if params.get("type") != "error":
                return
            if _stack_has_extension(params.get("stackTrace")):
                return
            parts = []
            for arg in params.get("args") or []:
                if "value" in arg:
                    parts.append(str(arg["value"]))
                elif "description" in arg:
                    parts.append(str(arg["description"]))
            msg = " ".join(parts) or "console.error"
            with self.lock:
                self.console_errors.append(msg.splitlines()[0][:240])
        elif method == "Network.responseReceived":
            resp = params.get("response") or {}
            url = str(resp.get("url") or "")
            if _is_extension_url(url):
                return
            status = int(resp.get("status") or 0)
            if status >= 400:
                with self.lock:
                    self.http_errors.append(f"HTTP {status} {url}")


class SmokeHTTPHandler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".js": "text/javascript; charset=utf-8",
        ".mjs": "text/javascript; charset=utf-8",
        ".css": "text/css; charset=utf-8",
        ".html": "text/html; charset=utf-8",
        ".svg": "image/svg+xml",
        ".png": "image/png",
        ".json": "application/json",
        ".webmanifest": "application/manifest+json",
    }

    status_state: dict[str, Any] = MOCK_STATUS
    mode_requests: list[tuple[str, dict[str, Any]]] = []
    offer_requests: list[dict[str, Any]] = []
    win_modes: list[dict[str, int]] = []
    race_hooks: dict[str, Any] = {}

    def log_message(self, format: str, *args: Any) -> None:
        pass

    def _send_json(self, payload: dict[str, Any] | list[Any], status: int = 200) -> None:
        body = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:
        path = urllib.parse.urlsplit(self.path).path
        if path == "/api/status":
            body = json.dumps(self.status_state).encode("utf-8")
            gate = self.race_hooks.get("stale_status_gate")
            if gate is not None and not gate.is_set():
                with self.race_hooks["lock"]:
                    self.race_hooks["stale_held"] += 1
                gate.wait(timeout=5.0)
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                with self.race_hooks["lock"]:
                    self.race_hooks["stale_sent"] += 1
                return
            self._send_json(self.status_state)
            return
        if path == "/api/config":
            self._send_json({})
            return
        if path.startswith("/api/displays/") and path.endswith("/modes"):
            self._send_json(self.win_modes)
            return
        if path.startswith("/api/sessions/") and path.endswith("/stats"):
            self._send_json({})
            return
        if path == "/presentation-watchdog.js":
            src = Path(__file__).resolve().parents[3] / "web" / "presentation-watchdog.js"
            body = src.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "text/javascript; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if path == "/favicon.ico":
            self.send_response(204)
            self.end_headers()
            return
        if path.startswith("/display/"):
            self.path = "/index.html"
        super().do_GET()

    def do_POST(self) -> None:
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length > 0 else b""
        body: dict[str, Any] = {}
        if raw:
            try:
                body = json.loads(raw.decode("utf-8"))
            except ValueError:
                body = {}
        path = urllib.parse.urlsplit(self.path).path
        if path == "/api/offer":
            self.offer_requests.append(body)
            self._send_json({"sessionID": "smoke-1", "sdp": ""})
            return
        if path.startswith("/api/displays/") and path.endswith("/mode"):
            post_gate = self.race_hooks.get("mode_post_gate")
            if post_gate is not None and not post_gate.is_set():
                self.race_hooks["mode_post_seen"].set()
                post_gate.wait(timeout=5.0)
            self.mode_requests.append((path, body))
            disp_id = urllib.parse.unquote(path[len("/api/displays/"):-len("/mode")])
            for disp in self.status_state.get("displays") or []:
                if disp.get("id") == disp_id:
                    w = int(body.get("width") or disp["width"])
                    h = int(body.get("height") or disp["height"])
                    if self.status_state.get("platform") == "windows":
                        disp["width"] = w
                        disp["height"] = h
                        disp["pixelWidth"] = w
                        disp["pixelHeight"] = h
                    else:
                        scale = 2 if body.get("hiDPI") else 1
                        disp["width"] = w
                        disp["height"] = h
                        disp["pixelWidth"] = w * scale
                        disp["pixelHeight"] = h * scale
                    payload = dict(disp)
                    if self.race_hooks.get("mode_reconnect_required"):
                        payload["reconnectRequired"] = True
                    self._send_json(payload)
                    return
        self._send_json({"ok": True})

    def do_DELETE(self) -> None:
        self._send_json({"ok": True})


def run_swap_ctrl_cmd_check(
    cdp: Any,
    session_id: str,
    status_state: dict[str, Any],
    wait_until: Any,
) -> None:
    """Verify cross-OS Swap Ctrl / Cmd UI toggle swaps ControlLeft <-> MetaLeft in binary DataChannel frames."""
    is_mac = bool(cdp.evaluate("/Mac/i.test(navigator.platform || navigator.userAgent || '')", session_id))
    status_state["platform"] = "windows" if is_mac else "macos"
    status_state["displays"] = [
        {
            "id": "swap-1",
            "name": "Swap Display",
            "width": 1920,
            "height": 1080,
            "pixelWidth": 1920,
            "pixelHeight": 1080,
            "primary": True,
            "isVirtual": False,
        }
    ]
    cdp.evaluate(
        """(() => {
          localStorage.removeItem('tailremote.swapCtrlCmd');
          window.__swapOrigCreateDC = RTCPeerConnection.prototype.createDataChannel;
          window.__swapKeyFrames = [];
          window.__swapInputOpen = false;
          const dec = new TextDecoder();
          RTCPeerConnection.prototype.createDataChannel = function (label, opts) {
            if (label === 'input') {
              window.__swapInputOpen = true;
              return {
                label,
                readyState: 'open',
                bufferedAmount: 0,
                bufferedAmountLowThreshold: 0,
                addEventListener() {},
                removeEventListener() {},
                close() {},
                send(data) {
                  const u8 = data instanceof Uint8Array
                    ? data
                    : ArrayBuffer.isView(data)
                      ? new Uint8Array(data.buffer, data.byteOffset, data.byteLength)
                      : data instanceof ArrayBuffer
                        ? new Uint8Array(data)
                        : null;
                  if (u8 && u8.length >= 4 && (u8[0] === 5 || u8[0] === 6)) {
                    const n = u8[3];
                    window.__swapKeyFrames.push({
                      op: u8[0],
                      mods: u8[1],
                      repeat: u8[2],
                      code: dec.decode(u8.subarray(4, 4 + n)),
                    });
                  }
                },
              };
            }
            return window.__swapOrigCreateDC.call(this, label, opts);
          };
          document.getElementById('reconnect').click();
        })()""",
        session_id,
    )
    try:
        wait_until(
            lambda: cdp.evaluate("location.pathname === '/display/swap-1' && window.__swapInputOpen === true", session_id),
            "Timed out loading swap-1 with intercepted input DataChannel",
        )
        res = cdp.evaluate(
            """(() => {
              const stage = document.getElementById('stage');
              const firePair = () => {
                window.__swapKeyFrames.length = 0;
                stage.focus();
                stage.dispatchEvent(new KeyboardEvent('keydown', { code: 'ControlLeft', key: 'Control', ctrlKey: true, cancelable: true, bubbles: true }));
                stage.dispatchEvent(new KeyboardEvent('keyup', { code: 'ControlLeft', key: 'Control', ctrlKey: false, cancelable: true, bubbles: true }));
                stage.dispatchEvent(new KeyboardEvent('keydown', { code: 'MetaLeft', key: 'Meta', metaKey: true, cancelable: true, bubbles: true }));
                stage.dispatchEvent(new KeyboardEvent('keyup', { code: 'MetaLeft', key: 'Meta', metaKey: false, cancelable: true, bubbles: true }));
                return window.__swapKeyFrames.slice();
              };
              const findSwapButtons = () => {
                document.getElementById('qualityButton').click();
                const details = document.querySelector('#panel details');
                if (details) details.open = true;
                for (const field of document.querySelectorAll('#panel .field')) {
                  if (field.textContent.includes('Swap Ctrl / Cmd')) {
                    const btns = [...field.querySelectorAll('button')];
                    return { off: btns[0] || null, on: btns[1] || null };
                  }
                }
                return { off: null, on: null };
              };
              const before = firePair();
              const { off, on } = findSwapButtons();
              if (!off || !on) return { error: 'Swap Ctrl / Cmd segmented control not found' };
              const initialOff = off.getAttribute('aria-pressed');
              on.click();
              const onPressed = on.getAttribute('aria-pressed');
              const storedOn = localStorage.getItem('tailremote.swapCtrlCmd');
              document.getElementById('panel').close();
              const swapped = firePair();
              const again = findSwapButtons();
              again.off.click();
              const offPressed = again.off.getAttribute('aria-pressed');
              const storedOff = localStorage.getItem('tailremote.swapCtrlCmd');
              document.getElementById('panel').close();
              return { before, swapped, initialOff, onPressed, storedOn, offPressed, storedOff };
            })()""",
            session_id,
        )
        expected_before = [
            {"op": 5, "mods": 2, "repeat": 0, "code": "ControlLeft"},
            {"op": 6, "mods": 0, "repeat": 0, "code": "ControlLeft"},
            {"op": 5, "mods": 8, "repeat": 0, "code": "MetaLeft"},
            {"op": 6, "mods": 0, "repeat": 0, "code": "MetaLeft"},
        ]
        expected_swapped = [
            {"op": 5, "mods": 8, "repeat": 0, "code": "MetaLeft"},
            {"op": 6, "mods": 0, "repeat": 0, "code": "MetaLeft"},
            {"op": 5, "mods": 2, "repeat": 0, "code": "ControlLeft"},
            {"op": 6, "mods": 0, "repeat": 0, "code": "ControlLeft"},
        ]
        if (
            res.get("error")
            or res.get("before") != expected_before
            or res.get("swapped") != expected_swapped
            or res.get("initialOff") != "true"
            or res.get("onPressed") != "true"
            or res.get("storedOn") != "1"
            or res.get("offPressed") != "true"
            or res.get("storedOff") != "0"
        ):
            raise RuntimeError(f"Cross-OS Swap Ctrl / Cmd E2E check failed: {res!r}")
    finally:
        cdp.evaluate(
            """(() => {
              if (window.__swapOrigCreateDC) {
                RTCPeerConnection.prototype.createDataChannel = window.__swapOrigCreateDC;
                delete window.__swapOrigCreateDC;
              }
              localStorage.removeItem('tailremote.swapCtrlCmd');
            })()""",
            session_id,
        )


def run_presentation_watchdog_check(cdp: CDPClient, session_id: str) -> None:
    res = cdp.evaluate(
        """(async () => {
          const { createPresentationWatchdog } = await import('/presentation-watchdog.js');
          const canvas = document.createElement('canvas');
          canvas.width = 64;
          canvas.height = 64;
          const ctx = canvas.getContext('2d');
          let tick = 0;
          let drawing = true;
          const draw = () => {
            if (!drawing) return;
            ctx.fillStyle = tick % 2 === 0 ? '#1188ff' : '#ff6622';
            ctx.fillRect(0, 0, 64, 64);
            tick++;
          };
          draw();
          const drawTimer = setInterval(draw, 33);
          const stream = canvas.captureStream(30);
          const video = document.createElement('video');
          video.muted = true;
          video.playsInline = true;
          video.style.cssText = 'position:fixed;width:64px;height:64px;opacity:0.01;pointer-events:none';
          document.body.appendChild(video);

          const waitFor = async (pred, timeoutMs = 3000) => {
            const deadline = performance.now() + timeoutMs;
            while (performance.now() < deadline) {
              if (pred()) return true;
              await new Promise((r) => setTimeout(r, 25));
            }
            return pred();
          };

          let watchdog = null;
          let onPause = null;
          let onPlaying = null;
          try {
            if (typeof video.requestVideoFrameCallback !== 'function') {
              return { error: 'requestVideoFrameCallback missing' };
            }
            video.srcObject = stream;
            await video.play();

            let active = true;
            let decoded = 0;
            let resumeCalls = 0;
            let keyframeCalls = 0;
            let reconnectCalls = 0;
            let srcClearedObserved = false;
            let blockRvfc = false;

            const origRvfc = video.requestVideoFrameCallback.bind(video);
            video.requestVideoFrameCallback = (cb) => origRvfc((...args) => {
              if (!blockRvfc) cb(...args);
            });

            const origSrcDesc = Object.getOwnPropertyDescriptor(HTMLMediaElement.prototype, 'srcObject');
            Object.defineProperty(video, 'srcObject', {
              configurable: true,
              get() { return origSrcDesc.get.call(this); },
              set(v) {
                if (v === null) srcClearedObserved = true;
                origSrcDesc.set.call(this, v);
              },
            });

            watchdog = createPresentationWatchdog({
              video,
              isSessionActive: () => active,
              readDiag: async () => {
                decoded += 15;
                return { framesDecoded: decoded };
              },
              onResumeVideo: () => {
                resumeCalls++;
                video.play().catch(() => {});
              },
              onRequestKeyframe: () => { keyframeCalls++; },
              onReconnect: () => { reconnectCalls++; },
              checkIntervalMs: 80,
            });
            onPause = () => watchdog.onPause();
            onPlaying = () => watchdog.onPlaying();
            video.addEventListener('pause', onPause);
            video.addEventListener('playing', onPlaying);

            watchdog.start();
            // 1) Healthy playback with live canvas frames must not trigger recovery
            await new Promise((r) => setTimeout(r, 200));
            const healthyNoTrigger = keyframeCalls === 0 && resumeCalls === 0 && reconnectCalls === 0;

            // 2) Stalled presentation triggers Stage 1 rebind; resuming frames recovers rVFC without Stage 2
            drawing = false;
            const stage1Ok = await waitFor(() => keyframeCalls >= 1 && resumeCalls >= 1 && video.srcObject === stream);
            drawing = true;
            await new Promise((r) => setTimeout(r, 200));
            const recoveredNoEscalation = reconnectCalls === 0 && video.srcObject === stream && !video.paused;

            // 3) Persistent compositor stall (rVFC never delivers even after rebind) escalates to Stage 2 once
            keyframeCalls = 0;
            resumeCalls = 0;
            reconnectCalls = 0;
            blockRvfc = true;
            const stage1Persistent = await waitFor(() => keyframeCalls >= 1 && resumeCalls >= 1 && video.srcObject === stream);
            const stage2Ok = await waitFor(() => reconnectCalls === 1);
            await new Promise((r) => setTimeout(r, 180));
            const boundedReconnect = reconnectCalls === 1;

            return {
              healthyNoTrigger,
              srcClearedObserved,
              stage1Ok,
              recoveredNoEscalation,
              stage1Persistent,
              stage2Ok,
              boundedReconnect,
            };
          } finally {
            watchdog?.stop();
            if (onPause) video.removeEventListener('pause', onPause);
            if (onPlaying) video.removeEventListener('playing', onPlaying);
            delete video.requestVideoFrameCallback;
            delete video.srcObject;
            clearInterval(drawTimer);
            video.srcObject = null;
            video.remove();
            for (const track of stream.getTracks()) track.stop();
          }
        })()""",
        session_id,
    )
    if (
        not isinstance(res, dict)
        or res.get("error")
        or not res.get("healthyNoTrigger")
        or not res.get("srcClearedObserved")
        or not res.get("stage1Ok")
        or not res.get("recoveredNoEscalation")
        or not res.get("stage1Persistent")
        or not res.get("stage2Ok")
        or not res.get("boundedReconnect")
    ):
        raise RuntimeError(f"Real-browser presentation watchdog check failed: {res!r}")


def run_ios_auto_hevc_check(
    cdp: Any,
    session_id: str,
    status_state: dict[str, Any],
    offer_requests: list[dict[str, Any]],
    wait_until: Any,
) -> None:
    """Verify minified viewer auto-selects H.265 on iOS WebKit when smooth is false."""
    prev_codecs = list(status_state.get("codecs", []))
    prev_displays = list(status_state.get("displays", []))
    ios_ua = (
        "Mozilla/5.0 (iPhone; CPU iPhone OS 18_7 like Mac OS X) "
        "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/27.3 Mobile/15E148 Safari/604.1"
    )
    desktop_ua = (
        "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) "
        "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/135.0.0.0 Safari/537.36"
    )
    status_state["codecs"] = ["H265", "H264"]
    status_state["displays"] = [
        {"id": 1, "name": "Main", "width": 1920, "height": 1080, "pixelWidth": 2560, "pixelHeight": 1440, "main": True}
    ]
    try:
        cdp.call("Emulation.setUserAgentOverride", {"userAgent": ios_ua}, session_id)
        cdp.evaluate(
            """(() => {
              window.__trOrigCreateOffer = RTCPeerConnection.prototype.createOffer;
              window.__trOrigSetLocal = RTCPeerConnection.prototype.setLocalDescription;
              window.__trOrigSetRemote = RTCPeerConnection.prototype.setRemoteDescription;
              window.__trOrigSetCodecPrefs = RTCRtpTransceiver.prototype.setCodecPreferences;
              window.__trOrigGetCaps = RTCRtpReceiver.getCapabilities;
              window.__trOrigMc = Object.getOwnPropertyDescriptor(Navigator.prototype, 'mediaCapabilities');
              window.__trLastCodecPrefs = [];
              localStorage.removeItem('tr.codec');
              localStorage.setItem('tr.mc.v1', JSON.stringify({
                ua: navigator.userAgent,
                map: {
                  'hevc:150:2560x1440@60': false,
                  'hevc:123:2560x1440@60': false,
                  'hevc:120:1920x1080@60': false,
                  'hevc:93:1280x720@60': false,
                },
              }));
              RTCRtpReceiver.getCapabilities = (kind) => kind === 'video'
                ? { codecs: [
                    { mimeType: 'video/H264', clockRate: 90000, sdpFmtpLine: 'packetization-mode=1;profile-level-id=640033' },
                    { mimeType: 'video/H265', clockRate: 90000, sdpFmtpLine: '' },
                  ] }
                : window.__trOrigGetCaps.call(RTCRtpReceiver, kind);
              RTCRtpTransceiver.prototype.setCodecPreferences = function(codecs) {
                window.__trLastCodecPrefs = codecs.map((c) => c.mimeType);
              };
              Object.defineProperty(navigator, 'mediaCapabilities', {
                configurable: true,
                value: {
                  async decodingInfo(cfg) {
                    const ct = String(cfg?.video?.contentType || '');
                    if (/h265/i.test(ct)) return { supported: true, smooth: false, powerEfficient: true };
                    return { supported: true, smooth: true, powerEfficient: true };
                  },
                },
              });
              const offerSdp = [
                'v=0', 'o=- 1 2 IN IP4 127.0.0.1', 's=-', 't=0 0',
                'm=video 9 UDP/TLS/RTP/SAVPF 96 97',
                'a=rtpmap:96 H265/90000',
                'a=rtpmap:97 H264/90000',
                'a=fmtp:97 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=64001f',
                '',
              ].join('\\r\\n');
              RTCPeerConnection.prototype.createOffer = async () => ({ type: 'offer', sdp: offerSdp });
              RTCPeerConnection.prototype.setLocalDescription = async function(desc) {
                Object.defineProperty(this, 'localDescription', { configurable: true, value: desc });
                Object.defineProperty(this, 'iceGatheringState', { configurable: true, value: 'complete' });
              };
              RTCPeerConnection.prototype.setRemoteDescription = async () => {};
            })()""",
            session_id,
        )
        base_len = len(offer_requests)
        cdp.evaluate("document.getElementById('reconnect').click()", session_id)
        wait_until(lambda: len(offer_requests) > base_len, "iOS Auto HEVC /api/offer request")
        ios_offer = offer_requests[-1]
        ios_cache = cdp.evaluate("JSON.parse(localStorage.getItem('tr.mc.v1') || '{}')", session_id)
        if (
            ios_offer.get("preferredCodec") != "H265"
            or (ios_offer.get("hevcLevel") or 0) < 150
            or "a=fmtp:96 level-id=150;tx-mode=SRST" not in str(ios_offer.get("sdp", ""))
            or ios_cache.get("map", {}).get("hevc:150:2560x1440@60") is not False
            or ios_cache.get("map", {}).get("hevc-pe:150:2560x1440@60") is not True
        ):
            raise RuntimeError(f"iOS Auto HEVC offer failed: offer={ios_offer!r}, cache={ios_cache!r}")

        cdp.call("Emulation.setUserAgentOverride", {"userAgent": desktop_ua}, session_id)
        base_len = len(offer_requests)
        cdp.evaluate("document.getElementById('reconnect').click()", session_id)
        wait_until(lambda: len(offer_requests) > base_len, "Desktop Auto HEVC /api/offer request")
        desktop_offer = offer_requests[-1]
        if desktop_offer.get("preferredCodec") == "H265":
            raise RuntimeError(f"Desktop browser must not auto-select H265 when smooth=false: {desktop_offer!r}")
    finally:
        status_state["codecs"] = prev_codecs
        status_state["displays"] = prev_displays
        cdp.call("Emulation.setUserAgentOverride", {"userAgent": desktop_ua}, session_id)
        cdp.evaluate(
            """(() => {
              localStorage.removeItem('tr.mc.v1');
              if (window.__trOrigCreateOffer) RTCPeerConnection.prototype.createOffer = window.__trOrigCreateOffer;
              if (window.__trOrigSetLocal) RTCPeerConnection.prototype.setLocalDescription = window.__trOrigSetLocal;
              if (window.__trOrigSetRemote) RTCPeerConnection.prototype.setRemoteDescription = window.__trOrigSetRemote;
              if (window.__trOrigSetCodecPrefs) RTCRtpTransceiver.prototype.setCodecPreferences = window.__trOrigSetCodecPrefs;
              if (window.__trOrigGetCaps) RTCRtpReceiver.getCapabilities = window.__trOrigGetCaps;
              if (window.__trOrigMc) Object.defineProperty(navigator, 'mediaCapabilities', window.__trOrigMc);
              else delete navigator.mediaCapabilities;
              delete window.__trOrigCreateOffer;
              delete window.__trOrigSetLocal;
              delete window.__trOrigSetRemote;
              delete window.__trOrigSetCodecPrefs;
              delete window.__trOrigGetCaps;
              delete window.__trOrigMc;
              delete window.__trLastCodecPrefs;
            })()""",
            session_id,
        )

