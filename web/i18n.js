export const I18N_VERSION = '51231ed4ae6c';

export const SUPPORTED_LOCALES = [
  'en',
  'zh-Hans',
  'zh-Hant',
  'ja',
  'ko',
  'de',
  'fr',
  'es',
  'pt',
];

const SUPPORTED_SET = new Set(SUPPORTED_LOCALES);
// Locale packs ship with the host and are served from the same origin.
const DEFAULT_CDN_BASE = '/i18n';
const DEFAULT_FETCH_TIMEOUT_MS = 4000;
const STORAGE_PREFIX = 'tailremote.i18n.';

const EN_DICT = {
  "stage.aria": "Remote desktop",
  "hud.connecting": "Connecting…",
  "hud.waiting": "Waiting…",
  "hud.loss": "{pct}% loss",
  "net.slowHint": "Slow connection",
  "net.slowHintCheckRelay": "Slow connection · Check relay in Stream",
  "net.switchedH264": "Switched to H.264 for smoother playback.",
  "toast.dismiss": "Dismiss",
  "drop.downloads.title": "Downloads",
  "drop.desktop.title": "Desktop",
  "drop.clipboard.title": "Clipboard",
  "drop.default": "Default",
  "drop.copyToDesktop": "Copy to Desktop",
  "drop.copyToFolder": "Copy to {name}",
  "drop.copyToDownloads": "Copy to Downloads",
  "drop.pasteInto": "Drop to paste into {name}",
  "mouse.controls": "Mouse controls",
  "mouse.left.aria": "Left click or hold to drag",
  "mouse.mid.aria": "Middle click or hold to drag",
  "mouse.right.aria": "Right click or hold to drag",
  "keys.special": "Special keys",
  "keys.hide": "Hide keyboard",
  "conn.connecting": "Connecting to your desktop…",
  "conn.connectingTo": "Connecting to {name}…",
  "conn.authPrompt": "Enter access code to connect",
  "conn.authPlaceholder": "Access code",
  "conn.connect": "Connect",
  "conn.badToken": "Incorrect passcode.",
  "conn.switchDirection": "Disconnect and switch",
  "conn.cancel": "Cancel",
  "conn.reconnect": "Reconnect",
  "conn.failed": "Couldn’t connect to the remote desktop.",
  "ai.copy": "Copy for AI",
  "ai.copied": "Copied · Paste to AI",
  "conn.enableDataSaver": "Enable Data Saver",
  "conn.tryH264": "Switch to H.264",
  "conn.diagIce": "Connecting to host…",
  "conn.diagNoVideo": "Connected · waiting for video…",
  "conn.diagDecode": "Connected · starting video…",
  "conn.addVirtual": "Add virtual display",
  "conn.sameDevice": "This is your own desktop. Choose another desktop from the TailRemote menu.",
  "conn.displayGone": "This display is no longer connected.",
  "conn.needScreenPerm": "Enable Screen Recording on the host to view its desktop.",
  "conn.noDisplay": "No display connected on this device.",
  "conn.desktopUnavailable": "Sign in to your Linux desktop to start streaming.",
  "conn.desktopRoot": "Sign in to your Linux desktop and run TailRemote as your regular user instead of root.",
  "conn.activeOtherTab": "This display is active in another tab.",
  "conn.noWebRTC": "This browser cannot show the remote desktop. Try another browser.",
  "conn.directionSwitched": "Control switched to the other desktop.",
  "conn.lost": "Connection lost.",
  "unlock.title": "Unlock your desktop",
  "unlock.password": "Password",
  "unlock.submit": "Unlock",
  "unlock.incorrect": "Incorrect password. Try again.",
  "unlock.limited": "Too many attempts. Try again in a minute.",
  "unlock.failed": "Could not unlock. Try again.",
  "unlock.unavailable": "Unlock this desktop on the host.",
  "conn.sessionLocked": "The host is locked. Unlock it on the host, then reconnect.",
  "conn.reverseControl": "{name} is controlling this device. Switching will disconnect its remote desktop sessions with this device.",
  "conn.kept": "Existing connection kept.",
  "toolbar.aria": "Desktop controls",
  "toolbar.pin": "Pin toolbar",
  "toolbar.pinTitle": "Pin toolbar (keep visible)",
  "toolbar.unpinTitle": "Unpin toolbar (auto-hide)",
  "toolbar.display": "Display",
  "toolbar.displayTitle": "Display & resolution",
  "toolbar.stream": "Stream",
  "toolbar.streamTitle": "Stream & connection",
  "toolbar.sound": "Sound",
  "toolbar.mute": "Mute remote sound",
  "toolbar.unmute": "Unmute remote sound",
  "toolbar.mouse": "Mouse",
  "toolbar.mouseAria": "Toggle mouse buttons",
  "toolbar.keys": "Keys",
  "toolbar.fullscreen": "Full screen",
  "toolbar.exitFullscreen": "Exit full screen",
  "toolbar.fullscreenAria": "Toggle full screen",
  "toolbar.showControls": "Show controls",
  "toolbar.remoteInput": "Remote text input",
  "panel.displays": "Displays",
  "panel.scale": "Scale",
  "panel.fit": "Fit",
  "panel.actual": "1:1",
  "panel.openNewTab": "Open in new tab",
  "panel.openNamedNewTab": "Open {name} in new tab",
  "panel.removeVirtual": "Remove virtual display",
  "panel.addVirtualRow": "+ Add virtual display",
  "panel.addingVirtualDriver": "Setting up virtual display… approve any Windows driver prompt if shown",
  "panel.addVirtualTitle": "Create a virtual display matched 1:1 to this screen",
  "panel.streamMode": "Mode",
  "panel.auto": "Maxxing",
  "panel.dataSaver": "Data Saver",
  "panel.streamModeDesc": "Sharp image with best smoothness when possible. Data Saver uses less bandwidth.",
  "panel.hostSound": "Host PC sound",
  "panel.hostSoundDesc": "Off silences the host PC speakers while you listen here. The original state is restored when the session ends.",
  "panel.statsHud": "Stats HUD",
  "panel.off": "Off",
  "panel.on": "On",
  "panel.sendCad": "Send Ctrl+Alt+Del",
  "sas.requiresUnlock": "Enable Remote Unlock in the Windows TailRemote app to send Ctrl+Alt+Del.",
  "panel.advanced": "Advanced & diagnostics",
  "panel.swapCtrlCmd": "Swap Ctrl / Cmd",
  "panel.relayFixAction": "Copy AI fix prompt",
  "panel.relayFixCopied": "Copied",
  "wol.section": "Offline devices on this LAN",
  "wol.offline": "Offline",
  "wol.wake": "Wake",
  "time.justNow": "just now",
  "time.minAgo": "{n}m ago",
  "time.hourAgo": "{n}h ago",
  "time.dayAgo": "{n}d ago",
  "wol.sentVia": "Wake packet sent via {host}",
  "wol.failed": "Could not wake device",
  "wolTarget.title": "Wake-on-LAN targets",
  "wolTarget.buttonAria": "Wake-on-LAN targets",
  "wolTarget.note": "Entries are saved in this browser only. The host sends the wake packet to the address and port you enter (router port forwarding to the sleeping PC is needed for external addresses).",
  "wolTarget.empty": "No saved targets yet. Add one below.",
  "wolTarget.name": "Name",
  "wolTarget.address": "Address (host / DDNS / IP)",
  "wolTarget.port": "Ports (comma-separated, e.g. 40007, 40009)",
  "wolTarget.mac": "MAC address",
  "wolTarget.add": "Add target",
  "wolTarget.save": "Save",
  "wolTarget.edit": "Edit",
  "wolTarget.delete": "Delete",
  "wolTarget.cancel": "Cancel",
  "wolTarget.sent": "Wake packet sent for {name} to {address}",
  "wolTarget.errName": "Enter a name.",
  "wolTarget.errNameLong": "Name is too long (max 64 characters).",
  "wolTarget.errAddress": "Enter a valid host name, DDNS name, or IPv4 address.",
  "wolTarget.errPort": "Port must be between 1 and 65535.",
  "wolTarget.errPortValue": "Port '{value}' is not valid. Enter numbers 1-65535 separated by commas (e.g. 40007, 40009).",
  "wolTarget.errMac": "MAC 주소 형식이 올바르지 않습니다. 34:5A:60:05:92:C4, 34-5A-60-05-92-C4, 345A600592C4, 345a.6005.92c4 중 한 가지 형식으로 입력하세요. (Enter a MAC address as 34:5A:60:05:92:C4, 34-5A-60-05-92-C4, 345A600592C4, or 345a.6005.92c4.)",
  "wolTarget.mode": "Wake method",
  "wolTarget.modeDirect": "General WoL",
  "wolTarget.modeIptime": "ipTIME only",
  "wolTarget.routerAddress": "Router address (e.g. 192.168.0.1:88)",
  "wolTarget.routerUser": "Router login ID",
  "wolTarget.routerPassword": "Router login password",
  "wolTarget.iptimeNote": "The router itself wakes the PC, so no port forwarding is needed. The MAC must be registered in the router's WOL list, and login captcha must be off. The password is saved in this browser's localStorage as plaintext; when waking, it is sent to your own connected host over the authenticated session for that one router login and is not stored on the host. The host must be on the router's LAN.",
  "wolTarget.sentIptime": "Asked the ipTIME router to wake {name}",
  "wolTarget.errRouterAddress": "Enter a valid router address (e.g. 192.168.0.1 or 192.168.0.1:88).",
  "wolTarget.errRouterUser": "Enter the router login ID.",
  "wolTarget.errRouterPassword": "Enter the router login password.",
  "wolTarget.help": "Help",
  "wolTarget.helpBody": "1) Turn on WoL in BIOS/UEFI\nRestart the PC and enable Wake on LAN / Power On By PCI-E / Resume by LAN in BIOS/UEFI setup (name varies by vendor). This cannot be changed from Windows.\n\n2) Turn on Windows settings\nIn the tailremote panel WoL window on the PC to wake, press 'Turn WoL on' to apply magic-packet wake, device wake arming, and Fast Startup off. Administrator approval may be required.\n\n3) Add a wake entry\nEnter a name, address (hostname/DDNS/IP), ports (default 9; separate several with commas, e.g. 40007, 40009), and MAC address. Entries are stored in this browser only. Find the MAC with ipconfig /all ('Physical Address') on the target PC; the hyphen form (34-5A-60-05-92-C4) can be pasted as-is, and colon, plain 12-digit, and dot forms are accepted too.\n\n4) Wake from outside (router port forwarding)\nThe wake signal is sent to UDP ports 7 and 9 plus every port in your entry, but port forwarding is needed per port. For example, forward external 40007 to internal 7 and external 40009 to internal 9, and enter '40007, 40009' in the entry ports field. Usually one rule is enough: external port = entry port, internal IP = sleeping PC (or broadcast 192.168.0.255), internal port 9. Use the router external IP or DDNS name as the entry address. Waking by LAN broadcast or peer relay needs no forwarding.\n\n5) Wake via an awake tailremote peer\nIf another tailremote device is awake on the same LAN, wake the offline PC from its peer list; no port forwarding needed.\n\n6) ipTIME only\nChoose 'ipTIME only' as the wake method and enter the router address (e.g. 192.168.0.1:88), router login ID/password, and the target MAC. The router wakes the PC itself, so no port forwarding is needed; the MAC must be registered in the router WOL list and login captcha must be off.\n\n7) If it does not wake\n- Check BIOS/UEFI WoL on, Fast Startup off\n- Check wired cable and adapter LED\n- Router may block broadcast; ARP entry may expire while off\n- Double NAT/CGNAT can make external forwarding impossible\n- Sleep (S3) usually wakes; shutdown (S5) depends on BIOS",
  "panel.relayFixPrompt": "Read https://github.com/endingx81/tailremote/blob/main/SKILL.md and diagnose why TailRemote on {host} is relayed via {path}{detail}, then help me switch to a direct P2P connection.",
  "mode.retina": "Retina",
  "mode.retinaAria": "Retina scaling",
  "mode.retinaNote": "macOS uses 1× or 2× scaling.",
  "mode.match": "Match my screen",
  "mode.matchSize": "Match my screen ({size})",
  "mode.matchedSize": "Matched ({size})",
  "mode.matchVirtualTitle": "Apply this resolution to the virtual display",
  "mode.matchPhysicalTitle": "Change the resolution on the host Mac’s monitor",
  "mode.restore": "Restore",
  "mode.useVirtual": "Use a virtual display",
  "mode.noPhysicalMonitor": "No physical monitor detected. Add a virtual display to match this screen.",
  "mode.hostResolution": "Host resolution",
  "transfer.uploadFailed": "Upload failed.",
  "transfer.networkError": "Network error during upload.",
  "transfer.copiedOn": "Copied on {name}",
  "transfer.copy": "Copy",
  "transfer.pasteTo": "Paste to {name}",
  "transfer.paste": "Paste",
  "transfer.downloadLabel": "Download \"{name}\" ({size})",
  "transfer.download": "Download",
  "transfer.fileCount": "{count} files",
  "transfer.queueAria": "File transfers",
  "transfer.queueTitle": "Transfers ({active} active)",
  "transfer.queueDone": "Transfers",
  "transfer.collapse": "Collapse",
  "transfer.expand": "Expand",
  "transfer.cancel": "Cancel",
  "transfer.cancelled": "Cancelled",
  "transfer.emptyFolder": "No files found in dropped folder.",
  "transfer.savedToDownloads": "Saved to Downloads",
  "transfer.savedToDesktop": "Saved to Desktop",
  "transfer.copiedToClipboard": "Copied to remote clipboard",
  "transfer.toastSavedDownloads": "Saved to Downloads · {summary}",
  "transfer.toastSavedDesktop": "Saved to Desktop · {summary}",
  "transfer.toastCopiedClipboard": "Copied to remote clipboard · {summary}",
  "transfer.savedToFolder": "Saved to {name}",
  "transfer.toastSavedFolder": "Saved to {name} · {summary}",
  "transfer.toastPastedInto": "Pasted into {name} · {summary}",
  "transfer.toastPasteManual": "Copied to remote clipboard — press {shortcut}",
  "transfer.etaSeconds": "{s}s left",
  "transfer.etaMinutes": "{m}m {s}s left",
  "transfer.folderProgress": "{name}/ ({done}/{total} files)",
  "transfer.multiProgress": "{count} items ({done}/{total} files)",
  "update.buttonAria": "Update host",
  "update.buttonTitle": "Update host to v{version}",
  "update.panelTitle": "New Version",
  "update.action": "Update Host",
  "update.downloading": "Downloading v{version}… {pct}%",
  "update.verifying": "Verifying update…",
  "update.installing": "Installing & restarting…",
  "update.reconnectingTitle": "Updating host to v{version}…",
  "update.reconnectingSub": "Reconnecting automatically once the host restarts.",
  "update.completedToast": "Host updated to v{version}",
  "update.failed": "Host update failed.",
};

const packs = Object.create(null);
const inFlight = new Map();
const listeners = new Set();
let localeOverride = null;
let currentLang = 'en';
let languageListenerBound = false;

function storageKey(lang) {
  return STORAGE_PREFIX + lang + '.' + I18N_VERSION;
}

function validatePack(obj) {
  if (!obj || typeof obj !== 'object' || Array.isArray(obj)) return null;
  const proto = Object.getPrototypeOf(obj);
  if (proto !== Object.prototype && proto !== null) return null;
  const out = Object.create(null);
  let count = 0;
  for (const [k, v] of Object.entries(obj)) {
    if (typeof v !== 'string') return null;
    if (!Object.prototype.hasOwnProperty.call(EN_DICT, k)) continue;
    out[k] = v;
    count++;
  }
  return count > 0 ? out : null;
}

function readCachedPack(lang) {
  try {
    if (typeof localStorage === 'undefined') return null;
    const key = storageKey(lang);
    const raw = localStorage.getItem(key);
    if (!raw) return null;
    const valid = validatePack(JSON.parse(raw));
    if (!valid) {
      localStorage.removeItem(key);
      return null;
    }
    return valid;
  } catch {
    return null;
  }
}

function writeCachedPack(lang, pack) {
  try {
    if (typeof localStorage === 'undefined') return;
    const prefix = STORAGE_PREFIX + lang + '.';
    const key = storageKey(lang);
    const stale = [];
    for (let i = 0; i < localStorage.length; i++) {
      const k = localStorage.key(i);
      if (k && k.startsWith(prefix) && k !== key) stale.push(k);
    }
    for (const k of stale) localStorage.removeItem(k);
    localStorage.setItem(key, JSON.stringify(pack));
  } catch {}
}

function resolveBaseUrl() {
  const custom = typeof globalThis !== 'undefined' ? globalThis.__TAILREMOTE_I18N_BASE__ : null;
  if (typeof custom === 'string' && custom.trim()) {
    return custom.trim().replace(/\/+$/, '');
  }
  return DEFAULT_CDN_BASE;
}

function resolveTimeoutMs() {
  const custom = typeof globalThis !== 'undefined' ? globalThis.__TAILREMOTE_I18N_TIMEOUT_MS__ : null;
  return Number.isFinite(custom) && custom > 0 ? custom : DEFAULT_FETCH_TIMEOUT_MS;
}

function fetchPack(lang) {
  if (typeof fetch !== 'function') return Promise.resolve(null);
  const existing = inFlight.get(lang);
  if (existing) return existing;
  const url = resolveBaseUrl() + '/' + encodeURIComponent(lang) + '.json?v=' + encodeURIComponent(I18N_VERSION);
  const controller = typeof AbortController === 'function' ? new AbortController() : null;
  let timer = null;
  const promise = (async () => {
    try {
      if (controller) {
        timer = setTimeout(() => controller.abort(), resolveTimeoutMs());
      }
      const res = await fetch(url, controller ? { signal: controller.signal } : undefined);
      if (!res || !res.ok) return null;
      return validatePack(await res.json());
    } catch {
      return null;
    } finally {
      if (timer !== null) clearTimeout(timer);
      inFlight.delete(lang);
    }
  })();
  inFlight.set(lang, promise);
  return promise;
}

function matchSupportedLanguage(raw) {
  if (!raw || typeof raw !== 'string') return null;
  const s = raw.trim();
  if (!s) return null;
  if (SUPPORTED_SET.has(s)) return s;
  const lower = s.toLowerCase();
  if (lower.startsWith('zh')) {
    if (lower.includes('hant') || lower.includes('tw') || lower.includes('hk') || lower.includes('mo')) {
      return 'zh-Hant';
    }
    return 'zh-Hans';
  }
  const base = lower.split(/[-_]/)[0];
  return SUPPORTED_SET.has(base) ? base : null;
}

export function normalizeLanguage(raw) {
  return matchSupportedLanguage(raw) ?? 'en';
}

export function detectBrowserLanguage() {
  if (typeof navigator === 'undefined') return 'en';
  const list = Array.isArray(navigator.languages) && navigator.languages.length
    ? navigator.languages
    : (navigator.language ? [navigator.language] : []);
  for (const raw of list) {
    const matched = matchSupportedLanguage(raw);
    if (matched) return matched;
  }
  return 'en';
}

currentLang = detectBrowserLanguage();
if (currentLang !== 'en') {
  const cached = readCachedPack(currentLang);
  if (cached) packs[currentLang] = cached;
}

export function t(key, vars) {
  const table = packs[currentLang];
  let text = (table && table[key]) ?? (Object.prototype.hasOwnProperty.call(EN_DICT, key) ? EN_DICT[key] : key);
  if (vars) {
    for (const [k, v] of Object.entries(vars)) {
      text = text.replaceAll('{' + k + '}', String(v));
    }
  }
  return text;
}

const appliedText = new WeakMap();
const appliedTitle = new WeakMap();
const appliedPlaceholder = new WeakMap();
const appliedAria = new WeakMap();

export function applyDomI18n(root = document) {
  for (const el of root.querySelectorAll('[data-i18n]')) {
    if (appliedText.has(el) && el.textContent !== appliedText.get(el)) continue;
    const next = t(el.dataset.i18n);
    el.textContent = next;
    appliedText.set(el, next);
  }
  for (const el of root.querySelectorAll('[data-i18n-title]')) {
    if (appliedTitle.has(el) && el.title !== appliedTitle.get(el)) continue;
    const next = t(el.dataset.i18nTitle);
    el.title = next;
    appliedTitle.set(el, next);
  }
  for (const el of root.querySelectorAll('[data-i18n-placeholder]')) {
    if (appliedPlaceholder.has(el) && el.placeholder !== appliedPlaceholder.get(el)) continue;
    const next = t(el.dataset.i18nPlaceholder);
    el.placeholder = next;
    appliedPlaceholder.set(el, next);
  }
  for (const el of root.querySelectorAll('[data-i18n-aria]')) {
    const cur = typeof el.getAttribute === 'function' ? el.getAttribute('aria-label') : undefined;
    if (appliedAria.has(el) && cur !== undefined && cur !== appliedAria.get(el)) continue;
    const next = t(el.dataset.i18nAria);
    el.setAttribute('aria-label', next);
    appliedAria.set(el, next);
  }
}

export function getLanguage() {
  return currentLang;
}

export function onLanguageChange(fn) {
  listeners.add(fn);
  return () => listeners.delete(fn);
}

function notifyListeners(lang) {
  for (const fn of listeners) {
    try { fn(lang); } catch {}
  }
}

function applyDom(lang) {
  if (typeof document !== 'undefined') {
    document.documentElement.lang = lang;
    applyDomI18n(document);
  }
}

function applyTargetLanguage(next) {
  const prev = currentLang;
  currentLang = next;
  if (next === 'en') {
    applyDom('en');
    if (prev !== 'en') notifyListeners('en');
    return Promise.resolve(true);
  }
  if (!packs[next]) {
    const cached = readCachedPack(next);
    if (cached) packs[next] = cached;
  }
  if (packs[next]) {
    applyDom(next);
    if (prev !== next) notifyListeners(next);
    return Promise.resolve(true);
  }
  applyDom('en');
  if (prev !== next) notifyListeners(next);
  return fetchPack(next).then((pack) => {
    if (!pack) return false;
    packs[next] = pack;
    writeCachedPack(next, pack);
    if (currentLang !== next) return false;
    applyDom(next);
    notifyListeners(next);
    return true;
  });
}

export function setLocale(lang) {
  if (lang === null || lang === undefined || lang === '') {
    localeOverride = null;
    return applyTargetLanguage(detectBrowserLanguage());
  }
  localeOverride = normalizeLanguage(lang);
  return applyTargetLanguage(localeOverride);
}

export function initLanguage() {
  const apply = () => applyTargetLanguage(localeOverride || detectBrowserLanguage());
  const pending = apply();
  if (!languageListenerBound && typeof window !== 'undefined') {
    languageListenerBound = true;
    window.addEventListener('languagechange', () => {
      if (!localeOverride) apply();
    });
  }
  return pending;
}

export function localizeError(raw, code, status) {
  if (code?.startsWith('unlock-')) {
    const key = code.slice(7);
    return t('unlock.' + (key === 'password' ? 'password' : ['incorrect', 'limited', 'unavailable'].includes(key) ? key : 'failed'));
  }
  if (code === 'no-physical-monitor') return t('mode.noPhysicalMonitor');
  if (code === 'vdd-not-installed') {
    return "Virtual display isn't installed yet. Add it in TailRemote on Windows.";
  }
  if (code === 'reverse-control') {
    return 'Another device is already controlling this host.';
  }
  if (code === 'session-locked') {
    return t('conn.sessionLocked');
  }
  const msg = typeof raw === 'string' ? raw.trim() : '';
  if (/^could not identify physical monitor\.?$/i.test(msg)) {
    return t('mode.noPhysicalMonitor');
  }
  if (!msg) return status ? 'Request failed. Please try again.' : 'File upload failed.';
  if (/\bsha-?256\b/i.test(msg) || /\b[0-9a-f]{64}\b/i.test(msg)) {
    return 'Could not verify the downloaded file. Please try again.';
  }
  if (
    /\bhttp(?:\s+status(?:\s+code)?)?\s+\d{3}\b/i.test(msg) ||
    /\bstatus(?:\s+code)?\s*[:=]?\s*\d{3}\b/i.test(msg)
  ) {
    return 'The host could not complete the request. Please try again.';
  }
  const cleaned = msg
    .replace(/\s*\(\s*(?:-?\d+|0x[0-9a-f]+)\s*\)/gi, '')
    .replace(/\s+\./g, '.')
    .trim();
  if (
    !cleaned ||
    /\b(?:coregraphics|cgerror|kcgerror|osstatus|hresult|nserror|nscocoaerrordomain|errno|webrtc|ice|sdp|hevc|h26[45]|decoder|decode|gpu|domexception|typeerror|invalidstateerror|operationerror|notallowederror|networkerror)\b/i.test(cleaned) ||
    /\b0x[0-9a-f]{4,}\b/i.test(cleaned)
  ) {
    return 'The host could not complete the request. Please try again.';
  }
  return cleaned;
}

export function localizeUnexpectedResponse() {
  return 'Host returned an unexpected response.';
}
