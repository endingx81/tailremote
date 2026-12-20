"""Real-browser CDP checks for Match Screen orientation and desktop 1:1 scaling."""

from __future__ import annotations

from typing import Any


def _open_target(cdp: Any) -> tuple[str, str]:
    target_id = cdp.call("Target.createTarget", {"url": "about:blank"})["targetId"]
    sid = cdp.call("Target.attachToTarget", {"targetId": target_id, "flatten": True})["sessionId"]
    cdp.call("Target.activateTarget", {"targetId": target_id})
    cdp.call("Page.enable", session_id=sid)
    cdp.call("Runtime.enable", session_id=sid)
    cdp.call("Network.enable", session_id=sid)
    return target_id, sid


def _close_target(cdp: Any, target_id: str, sid: str, *, clear_touch: bool = False) -> None:
    try:
        cdp.call("Emulation.clearDeviceMetricsOverride", session_id=sid)
    except Exception:
        pass
    if clear_touch:
        try:
            cdp.call("Emulation.setTouchEmulationEnabled", {"enabled": False}, session_id=sid)
        except Exception:
            pass
    try:
        cdp.call("Target.closeTarget", {"targetId": target_id})
    except Exception:
        pass


def run_match_screen_orientation_check(
    cdp: Any,
    base_url: str,
    status_state: dict[str, Any],
    mode_requests: list[tuple[str, dict[str, Any]]],
    wait_until: Any,
) -> None:
    """Verify Match Screen posts landscape width>height and portrait height>width under mobile CDP emulation."""
    prev_status = dict(status_state)
    status_state.clear()
    status_state.update({
        "name": "smoke-host",
        "platform": "macos",
        "codecs": ["H264"],
        "screenRecording": True,
        "accessibility": True,
        "virtualDisplays": True,
        "displayModes": True,
        "sameDevice": False,
        "displays": [
            {
                "id": "orient-1",
                "name": "Virtual Display",
                "width": 1920,
                "height": 1080,
                "pixelWidth": 1920,
                "pixelHeight": 1080,
                "primary": True,
                "isVirtual": False,
                "canRestore": False,
            }
        ],
        "language": "en",
        "update": None,
    })
    target_id, sid = _open_target(cdp)
    try:
        cdp.call(
            "Emulation.setTouchEmulationEnabled",
            {"enabled": True, "maxTouchPoints": 5},
            session_id=sid,
        )
        cdp.call(
            "Emulation.setDeviceMetricsOverride",
            {
                "width": 1180,
                "height": 820,
                "deviceScaleFactor": 2,
                "mobile": True,
                "screenWidth": 1180,
                "screenHeight": 820,
                "screenOrientation": {"type": "landscapePrimary", "angle": 90},
            },
            session_id=sid,
        )
        cdp.call("Page.navigate", {"url": f"{base_url}/display/orient-1"}, session_id=sid)
        wait_until(
            lambda: cdp.evaluate(
                "document.readyState === 'complete' && location.pathname === '/display/orient-1' && document.getElementById('displayButton')?.textContent?.trim() === 'Virtual Display'",
                sid,
            ),
            "Timed out loading orient-1 in landscape mobile emulation",
        )
        cdp.evaluate("document.getElementById('displayButton').click()", sid)
        wait_until(
            lambda: cdp.evaluate(
                "(() => { const p = document.getElementById('panel'); const fs = p?.querySelector('fieldset'); const b = p?.querySelector('[data-match]'); return Boolean(p?.open && fs && !fs.disabled && b && !b.disabled && /\\d+\\s*×\\s*\\d+/.test(b.textContent || '')); })()",
                sid,
            ),
            "Timed out waiting for landscape Match Screen button",
        )
        mode_requests.clear()
        cdp.evaluate("document.querySelector('#panel [data-match]').click()", sid)
        wait_until(
            lambda: len(mode_requests) >= 1,
            lambda: (
                f"Timed out waiting for landscape Match Screen POST /mode: "
                f"{cdp.evaluate('(() => { const b = document.querySelector(\"#panel [data-match]\"); const m = document.querySelector(\"#panel [data-message]\"); const fs = document.querySelector(\"#panel fieldset\"); return { text: b?.textContent, disabled: b?.disabled, fsDisabled: fs?.disabled, msg: m?.textContent }; })()', sid)!r}"
            ),
        )
        land_path, land_body = mode_requests[-1]
        if land_path != "/api/displays/orient-1/mode" or not (
            int(land_body.get("width") or 0) > int(land_body.get("height") or 0)
        ):
            raise RuntimeError(f"Expected landscape width > height in Match Screen POST: {mode_requests[-1]!r}")
        wait_until(
            lambda: cdp.evaluate("document.querySelector('#panel [data-match]')?.disabled === true", sid),
            "Timed out waiting for landscape Match Screen POST to settle",
        )

        cdp.call(
            "Emulation.setDeviceMetricsOverride",
            {
                "width": 393,
                "height": 852,
                "deviceScaleFactor": 3,
                "mobile": True,
                "screenWidth": 393,
                "screenHeight": 852,
                "screenOrientation": {"type": "portraitPrimary", "angle": 0},
            },
            session_id=sid,
        )
        cdp.evaluate(
            """(() => {
              document.getElementById('panel')?.close?.();
              window.dispatchEvent(new Event('resize'));
              document.getElementById('displayButton').click();
            })()""",
            sid,
        )
        wait_until(
            lambda: cdp.evaluate(
                "(() => { const p = document.getElementById('panel'); const fs = p?.querySelector('fieldset'); const b = p?.querySelector('[data-match]'); return Boolean(p?.open && fs && !fs.disabled && b && !b.disabled && /\\d+\\s*×\\s*\\d+/.test(b.textContent || '')); })()",
                sid,
            ),
            "Timed out waiting for portrait Match Screen button",
        )
        mode_requests.clear()
        cdp.evaluate("document.querySelector('#panel [data-match]').click()", sid)
        wait_until(
            lambda: len(mode_requests) >= 1,
            "Timed out waiting for portrait Match Screen POST /mode",
        )
        port_path, port_body = mode_requests[-1]
        if port_path != "/api/displays/orient-1/mode" or not (
            int(port_body.get("height") or 0) > int(port_body.get("width") or 0)
        ):
            raise RuntimeError(f"Expected portrait height > width in Match Screen POST: {mode_requests[-1]!r}")
    finally:
        status_state.clear()
        status_state.update(prev_status)
        _close_target(cdp, target_id, sid, clear_touch=True)


def run_desktop_actual_scaling_check(
    cdp: Any,
    base_url: str,
    status_state: dict[str, Any],
    wait_until: Any,
) -> None:
    """Verify desktop 1:1 (actual) scaling at DPR 2 renders 1x 1920px at 1920 CSS px and 2x 2880px at 1440 CSS px."""
    prev_status = dict(status_state)
    target_id, sid = _open_target(cdp)
    try:
        cdp.call(
            "Emulation.setDeviceMetricsOverride",
            {"width": 1600, "height": 1000, "deviceScaleFactor": 2, "mobile": False},
            session_id=sid,
        )
        cases = [
            ("scale-1x", "Scale 1x", 1920, 1080, 1920, 1080, 1920),
            ("scale-2x", "Scale 2x", 1440, 900, 2880, 1800, 1440),
        ]
        for disp_id, disp_name, logical_w, logical_h, pixel_w, pixel_h, expected_css_w in cases:
            status_state.clear()
            status_state.update({
                "name": "smoke-host",
                "platform": "macos",
                "codecs": ["H264"],
                "screenRecording": True,
                "accessibility": True,
                "virtualDisplays": True,
                "displayModes": True,
                "sameDevice": False,
                "displays": [
                    {
                        "id": disp_id,
                        "name": disp_name,
                        "width": logical_w,
                        "height": logical_h,
                        "pixelWidth": pixel_w,
                        "pixelHeight": pixel_h,
                        "primary": True,
                        "isVirtual": False,
                        "canRestore": False,
                    }
                ],
                "language": "en",
                "update": None,
            })
            cdp.call("Page.navigate", {"url": f"{base_url}/display/{disp_id}"}, session_id=sid)
            wait_until(
                lambda did=disp_id, dname=disp_name: cdp.evaluate(
                    f"location.pathname === '/display/{did}' && document.getElementById('displayButton')?.textContent?.trim() === '{dname}'",
                    sid,
                ),
                f"Timed out loading {disp_id} for desktop 1:1 scaling check",
            )
            cdp.evaluate(
                f"""(async () => {{
                  const canvas = document.createElement('canvas');
                  canvas.width = {pixel_w};
                  canvas.height = {pixel_h};
                  canvas.getContext('2d').fillRect(0, 0, {pixel_w}, {pixel_h});
                  const video = document.getElementById('screen');
                  if (window.__scaleStream) {{
                    for (const t of window.__scaleStream.getTracks()) t.stop();
                  }}
                  window.__scaleStream = canvas.captureStream(5);
                  video.srcObject = window.__scaleStream;
                  await video.play();
                  video.dispatchEvent(new Event('resize'));
                  document.getElementById('displayButton').click();
                }})()""",
                sid,
            )
            wait_until(
                lambda: cdp.evaluate(
                    "document.getElementById('panel')?.open === true && [...document.querySelectorAll('#panel button')].some((b) => b.textContent.trim() === '1:1')",
                    sid,
                ),
                f"Timed out opening Display panel 1:1 button for {disp_id}",
            )
            cdp.evaluate(
                """(() => {
                  const btn = [...document.querySelectorAll('#panel button')].find((b) => b.textContent.trim() === '1:1');
                  btn.click();
                  document.getElementById('panel')?.close?.();
                })()""",
                sid,
            )
            wait_until(
                lambda exp=expected_css_w: cdp.evaluate(
                    f"document.getElementById('stage').classList.contains('actualPixels') && Math.round(document.getElementById('screen').getBoundingClientRect().width) === {exp}",
                    sid,
                ),
                lambda exp=expected_css_w, did=disp_id: (
                    f"Desktop 1:1 scaling mismatch for {did} (expected {exp}): "
                    f"{cdp.evaluate('({ dpr: window.devicePixelRatio, rectW: document.getElementById(\"screen\").getBoundingClientRect().width, videoW: document.getElementById(\"screen\").videoWidth })', sid)!r}"
                ),
            )
    finally:
        try:
            cdp.evaluate(
                """(() => {
                  if (window.__scaleStream) {
                    for (const t of window.__scaleStream.getTracks()) t.stop();
                    delete window.__scaleStream;
                  }
                  localStorage.removeItem('tailremote.display.scale-1x');
                  localStorage.removeItem('tailremote.display.scale-2x');
                })()""",
                sid,
            )
        except Exception:
            pass
        status_state.clear()
        status_state.update(prev_status)
        _close_target(cdp, target_id, sid)


def run_desktop_and_orientation_checks(
    cdp: Any,
    base_url: str,
    status_state: dict[str, Any],
    mode_requests: list[tuple[str, dict[str, Any]]],
    wait_until: Any,
) -> None:
    run_match_screen_orientation_check(cdp, base_url, status_state, mode_requests, wait_until)
    run_desktop_actual_scaling_check(cdp, base_url, status_state, wait_until)
