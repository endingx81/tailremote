// Fork module (see FORK.md): remember the viewer display size mode
// (fit / actual pixels) last used for each target computer + display
// on this client only (browser localStorage), and restore it on the
// next connection. Same storage shape as fork-resolution.js: entries
// keyed by location.host + display id, plus 'virtual'/'last' aliases
// so a display whose id changed between connections still matches.
// Upstream already saved the mode per display id; the aliases are what
// make it survive a recreated virtual display or renumbered primary.
import { readStorage, writeStorage } from './api.js';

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

const key = (hostKey, displayId) => String(hostKey || '') + '|' + String(displayId || '');

export function loadSavedView(hostKey, displayId, aliases = []) {
  const all = loadAll();
  for (const id of [displayId, ...aliases]) {
    const mode = validViewMode(all[key(hostKey, id)]?.mode);
    if (mode) return { mode };
  }
  return null;
}

export function saveView(hostKey, displayId, mode, aliases = []) {
  const valid = validViewMode(mode);
  if (!valid || !displayId) return false;
  const all = loadAll();
  for (const id of [displayId, ...aliases, 'last']) {
    all[key(hostKey, id)] = { mode: valid };
  }
  writeStorage('localStorage', STORAGE_KEY, JSON.stringify(all));
  return true;
}
