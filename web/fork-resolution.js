// Fork module (see FORK.md): remember the host resolution last set for
// each target computer + display on the CONNECTING computer only. The
// preference belongs to the client (it is chosen for the client's own
// screen), so it lives in this browser's localStorage and is keyed by
// client id + target host + display: the same client keeps a separate
// entry per target, and a different client keeps its own entries in
// its own browser storage. The target host stores nothing; it only
// serves this viewer code, which is why a target still running a
// version without this module cannot offer the feature at all.
import { getClientId, readStorage, removeStorage, writeStorage } from './api.js';

const STORAGE_KEY = 'tailremote.fork.resolutions';

export function resolutionKey(hostKey, displayId, clientId = getClientId()) {
  return 'client:' + String(clientId || '') +
    '|target:' + String(hostKey || '') +
    '|display:' + String(displayId || '');
}

function legacyResolutionKey(hostKey, displayId) {
  return String(hostKey || '') + '|' + String(displayId || '');
}

// Entries saved before the client id became part of the key still
// belong to this client browser, so loading falls back to them.
function findSaved(all, hostKey, displayId, clientId) {
  const exact = validResolution(all[resolutionKey(hostKey, displayId, clientId)]);
  if (exact) return exact;
  const legacy = validResolution(all[legacyResolutionKey(hostKey, displayId)]);
  if (legacy) return legacy;
  return null;
}

export function validResolution(value) {
  if (!value || typeof value !== 'object') return null;
  const width = Number(value.width);
  const height = Number(value.height);
  if (!Number.isInteger(width) || !Number.isInteger(height)) return null;
  if (width < 320 || height < 200 || width > 32768 || height > 32768) return null;
  return { width, height, hiDPI: Boolean(value.hiDPI) };
}

function loadAll() {
  try {
    const parsed = JSON.parse(readStorage('localStorage', STORAGE_KEY) || '{}');
    return parsed && typeof parsed === 'object' && !Array.isArray(parsed) ? parsed : {};
  } catch {
    return {};
  }
}

// Display ids are not guaranteed stable across connections (a recreated
// virtual display can come back as a different DISPLAYn, and the primary
// display can change numbering), so every save also records alias entries:
// 'virtual' for virtual displays and 'last' for the most recent resolution
// set on this target. Loading falls back to the aliases the caller allows.
export function resolutionAliases(display) {
  return display?.isVirtual ? ['virtual'] : [];
}

export function loadSavedResolution(hostKey, displayId, aliases = [], clientId = getClientId()) {
  const all = loadAll();
  for (const id of [displayId, ...aliases]) {
    const saved = findSaved(all, hostKey, id, clientId);
    if (saved) return saved;
  }
  return null;
}

export function saveResolution(hostKey, displayId, resolution, aliases = [], clientId = getClientId()) {
  const valid = validResolution(resolution);
  if (!valid || !displayId) return false;
  const all = loadAll();
  for (const id of [displayId, ...aliases, 'last']) {
    all[resolutionKey(hostKey, id, clientId)] = valid;
    delete all[legacyResolutionKey(hostKey, id)];
  }
  writeStorage('localStorage', STORAGE_KEY, JSON.stringify(all));
  return true;
}

export function clearSavedResolution(hostKey, displayId, aliases = [], clientId = getClientId()) {
  const all = loadAll();
  const cleared = loadSavedResolution(hostKey, displayId, aliases, clientId);
  let changed = false;
  for (const id of [displayId, ...aliases, 'last']) {
    for (const key of [resolutionKey(hostKey, id, clientId), legacyResolutionKey(hostKey, id)]) {
      if (key in all) {
        delete all[key];
        changed = true;
      }
    }
  }
  // Drop stale entries under old display ids for the same resolution, so
  // restoring cannot resurrect it if an old id comes back.
  if (cleared) {
    const clientPrefix = 'client:' + String(clientId || '') +
      '|target:' + String(hostKey || '') + '|';
    const legacyPrefix = String(hostKey || '') + '|';
    for (const key of Object.keys(all)) {
      if (!key.startsWith(clientPrefix) && !key.startsWith(legacyPrefix)) continue;
      const value = validResolution(all[key]);
      if (value && value.width === cleared.width && value.height === cleared.height &&
          value.hiDPI === cleared.hiDPI) {
        delete all[key];
        changed = true;
      }
    }
  }
  if (!changed) return;
  if (Object.keys(all).length) writeStorage('localStorage', STORAGE_KEY, JSON.stringify(all));
  else removeStorage('localStorage', STORAGE_KEY);
}

// The resolution a display object is currently running at, in the shape
// saveResolution stores (Windows pixel size; macOS logical size + HiDPI).
export function currentDisplayResolution(display, platform) {
  if (!display) return null;
  if (platform === 'windows') {
    return validResolution({ width: display.pixelWidth, height: display.pixelHeight });
  }
  return validResolution({
    width: display.width,
    height: display.height,
    hiDPI: display.pixelWidth > display.width,
  });
}

// True when the display already runs at the saved resolution. Windows
// compares pixel size; macOS logical size plus the HiDPI scale factor.
export function resolutionMatches(display, saved, platform) {
  if (!display || !saved) return false;
  if (platform === 'windows') {
    return display.pixelWidth === saved.width && display.pixelHeight === saved.height;
  }
  const scale = saved.hiDPI ? 2 : 1;
  return (
    display.width === saved.width &&
    display.height === saved.height &&
    display.pixelWidth === saved.width * scale &&
    display.pixelHeight === saved.height * scale
  );
}

// Reconnect verification policy. The host restores the original mode
// about 3s after it sees no sessions, and applying a mode before the
// new session registers only resets that idle timer: a single check a
// few seconds after connecting can run before the restore fires (mode
// still matches, check ends, restore then reverts it) or re-apply
// before the session exists (restore fires again afterwards). So keep
// checking until the mode matches while a session is connected --
// only then can the idle restore no longer revert it -- or give up
// after maxMs so a host that keeps rejecting the mode is not spammed.
export const RESOLUTION_VERIFY = { intervalMs: 2000, maxMs: 30000 };

export function resolutionVerifyDecision({ elapsedMs, connected, matches }) {
  if (matches && connected) return 'done';
  if (elapsedMs >= RESOLUTION_VERIFY.maxMs) return 'give-up';
  return matches ? 'wait' : 'reapply';
}
