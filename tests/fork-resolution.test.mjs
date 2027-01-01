import test from 'node:test';
import assert from 'node:assert/strict';

import {
  clearSavedResolution,
  loadSavedResolution,
  resolutionMatches,
  saveResolution,
  validResolution,
} from '../web/fork-resolution.js';

function createMemoryStorage() {
  const data = new Map();
  return {
    getItem(k) { return data.has(k) ? data.get(k) : null; },
    setItem(k, v) { data.set(k, String(v)); },
    removeItem(k) { data.delete(k); },
  };
}

test('saved resolution is per target host and display, and clears', () => {
  const prev = Object.getOwnPropertyDescriptor(globalThis, 'localStorage');
  Object.defineProperty(globalThis, 'localStorage', {
    configurable: true,
    value: createMemoryStorage(),
  });
  try {
    assert.equal(loadSavedResolution('mypc:7443', 'disp1'), null);
    assert.equal(saveResolution('mypc:7443', 'disp1', { width: 2560, height: 1440 }), true);
    assert.deepEqual(loadSavedResolution('mypc:7443', 'disp1'), {
      width: 2560, height: 1440, hiDPI: false,
    });
    // Other target / other display stay untouched.
    assert.equal(loadSavedResolution('minipc:7443', 'disp1'), null);
    assert.equal(loadSavedResolution('mypc:7443', 'disp2'), null);
    // Updating overwrites, restore clears.
    saveResolution('mypc:7443', 'disp1', { width: 1920, height: 1080, hiDPI: true });
    assert.deepEqual(loadSavedResolution('mypc:7443', 'disp1'), {
      width: 1920, height: 1080, hiDPI: true,
    });
    clearSavedResolution('mypc:7443', 'disp1');
    assert.equal(loadSavedResolution('mypc:7443', 'disp1'), null);
  } finally {
    if (prev) Object.defineProperty(globalThis, 'localStorage', prev);
    else delete globalThis.localStorage;
  }
});

test('invalid resolutions are rejected', () => {
  assert.equal(validResolution(null), null);
  assert.equal(validResolution({ width: 0, height: 1080 }), null);
  assert.equal(validResolution({ width: 1920.5, height: 1080 }), null);
  assert.equal(validResolution({ width: 99999, height: 1080 }), null);
  assert.deepEqual(validResolution({ width: '1920', height: '1080' }), {
    width: 1920, height: 1080, hiDPI: false,
  });
});

test('resolutionMatches compares windows pixels and mac scale', () => {
  const win = { width: 1920, height: 1080, pixelWidth: 2560, pixelHeight: 1440 };
  assert.equal(resolutionMatches(win, { width: 2560, height: 1440 }, 'windows'), true);
  assert.equal(resolutionMatches(win, { width: 1920, height: 1080 }, 'windows'), false);
  const mac = { width: 1512, height: 982, pixelWidth: 3024, pixelHeight: 1964 };
  assert.equal(
    resolutionMatches(mac, { width: 1512, height: 982, hiDPI: true }, 'macos'),
    true,
  );
  assert.equal(
    resolutionMatches(mac, { width: 1512, height: 982, hiDPI: false }, 'macos'),
    false,
  );
  assert.equal(resolutionMatches(null, { width: 1, height: 1 }, 'windows'), false);
});
