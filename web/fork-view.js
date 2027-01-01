// Fork module (see FORK.md): remember the viewer display size mode
// (fit / actual pixels) last used for each target computer + display
// on the CONNECTING computer only (this browser's localStorage), and
// restore it on the next connection. Same storage shape as
// fork-resolution.js: entries keyed by client id + target host +
// display id, plus 'virtual'/'last' aliases so a display whose id
// changed between connections still matches. The target host stores
// nothing; it only serves this viewer code. Upstream already saved
// the mode per display id; the aliases are what make it survive a
// recreated virtual display or renumbered primary.
import { getClientId, readStorage, writeStorage } from './api.js';

const STORAGE_KEY = 'tailremote.fork.views';

export function validViewMode(mode) {
  return mode === 'fit' || mode === 'actual' ? mode : null;
}

export function viewAliases(display) {
  return display?.isVirtual ? ['virtual'] : [];
}

function loadAll() {
  try {
    const parsed = JSON.parse(readStorage('localStorage', STORAGE_KEY) || '{}');
    return parsed && typeof parsed === 'object' && !Array.isArray(parsed) ? parsed : {};
  } catch {
    return {};
  }
}

const key = (hostKey, displayId, clientId) =>
  'client:' + String(clientId || '') +
  '|target:' + String(hostKey || '') +
  '|display:' + String(displayId || '');
const legacyKey = (hostKey, displayId) => String(hostKey || '') + '|' + String(displayId || '');

function findSaved(all, hostKey, displayId, clientId) {
  const exact = validViewMode(all[key(hostKey, displayId, clientId)]?.mode);
  if (exact) return exact;
  const legacy = validViewMode(all[legacyKey(hostKey, displayId)]?.mode);
  if (legacy) return legacy;
  return null;
}

export function loadSavedView(hostKey, displayId, aliases = [], clientId = getClientId()) {
  const all = loadAll();
  for (const id of [displayId, ...aliases]) {
    const mode = findSaved(all, hostKey, id, clientId);
    if (mode) return { mode };
  }
  return null;
}

export function saveView(hostKey, displayId, mode, aliases = [], clientId = getClientId()) {
  const valid = validViewMode(mode);
  if (!valid || !displayId) return false;
  const all = loadAll();
  for (const id of [displayId, ...aliases, 'last']) {
    all[key(hostKey, id, clientId)] = { mode: valid };
    delete all[legacyKey(hostKey, id)];
  }
  writeStorage('localStorage', STORAGE_KEY, JSON.stringify(all));
  return true;
}
