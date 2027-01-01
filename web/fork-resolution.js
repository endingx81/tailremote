// Fork module (see FORK.md): remember the host resolution last set for
// each target computer + display on this client only (browser
// localStorage), and re-apply it automatically on the next connection.
// The host stores nothing. Key includes location.host so entries stay
// per target even if several targets share one browser profile origin
// setup; localStorage itself is already scoped to the target origin.
import { readStorage, removeStorage, writeStorage } from './api.js';

const STORAGE_KEY = 'tailremote.fork.resolutions';

export function resolutionKey(hostKey, displayId) {
  return String(hostKey || '') + '|' + String(displayId || '');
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

export function loadSavedResolution(hostKey, displayId) {
  return validResolution(loadAll()[resolutionKey(hostKey, displayId)]);
}

export function saveResolution(hostKey, displayId, resolution) {
  const valid = validResolution(resolution);
  if (!valid || !displayId) return false;
  const all = loadAll();
  all[resolutionKey(hostKey, displayId)] = valid;
  writeStorage('localStorage', STORAGE_KEY, JSON.stringify(all));
  return true;
}

export function clearSavedResolution(hostKey, displayId) {
  const all = loadAll();
  const key = resolutionKey(hostKey, displayId);
  if (!(key in all)) return;
  delete all[key];
  if (Object.keys(all).length) writeStorage('localStorage', STORAGE_KEY, JSON.stringify(all));
  else removeStorage('localStorage', STORAGE_KEY);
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
