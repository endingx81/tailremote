import test from 'node:test';
import assert from 'node:assert/strict';

import { loadSavedView, saveView, validViewMode, viewAliases } from '../web/fork-view.js';

function createMemoryStorage() {
  const data = new Map();
  return {
    getItem(k) { return data.has(k) ? data.get(k) : null; },
    setItem(k, v) { data.set(k, String(v)); },
    removeItem(k) { data.delete(k); },
  };
}

function withStorage(fn) {
  const prev = Object.getOwnPropertyDescriptor(globalThis, 'localStorage');
  Object.defineProperty(globalThis, 'localStorage', {
    configurable: true,
    value: createMemoryStorage(),
  });
  try { fn(); } finally {
    if (prev) Object.defineProperty(globalThis, 'localStorage', prev);
    else delete globalThis.localStorage;
  }
}

test('display size mode is per target and display, survives id change', () => {
  withStorage(() => {
    assert.equal(loadSavedView('mypc:7443', 'DISPLAY2', ['virtual']), null);
    assert.equal(saveView('mypc:7443', 'DISPLAY2', 'actual', ['virtual']), true);
    assert.deepEqual(loadSavedView('mypc:7443', 'DISPLAY2'), { mode: 'actual' });
    // Recreated virtual display with a new id still finds it.
    assert.deepEqual(loadSavedView('mypc:7443', 'DISPLAY3', ['virtual']), { mode: 'actual' });
    // Renumbered primary falls back to 'last'; other target untouched.
    assert.deepEqual(loadSavedView('mypc:7443', 'DISPLAY1', ['last']), { mode: 'actual' });
    assert.equal(loadSavedView('minipc:7443', 'DISPLAY2', ['virtual', 'last']), null);
    // Switching back to fit overwrites everywhere.
    saveView('mypc:7443', 'DISPLAY3', 'fit', ['virtual']);
    assert.deepEqual(loadSavedView('mypc:7443', 'DISPLAY3', ['virtual']), { mode: 'fit' });
    assert.deepEqual(loadSavedView('mypc:7443', 'DISPLAY9', ['last']), { mode: 'fit' });
  });
});

test('invalid view modes are rejected', () => {
  assert.equal(validViewMode('fit'), 'fit');
  assert.equal(validViewMode('actual'), 'actual');
  assert.equal(validViewMode('zoom'), null);
  assert.equal(validViewMode(null), null);
  withStorage(() => {
    assert.equal(saveView('mypc:7443', 'DISPLAY1', 'zoom'), false);
    assert.equal(loadSavedView('mypc:7443', 'DISPLAY1', ['last']), null);
  });
  assert.deepEqual(viewAliases({ isVirtual: true }), ['virtual']);
  assert.deepEqual(viewAliases({ isVirtual: false }), []);
  assert.deepEqual(viewAliases(null), []);
});

test('display size mode is keyed by connecting client + target', () => {
  withStorage(() => {
    saveView('mypc:7443', 'DISPLAY1', 'actual', [], 'client-a');
    saveView('mypc:7443', 'DISPLAY1', 'fit', [], 'client-b');
    assert.deepEqual(loadSavedView('mypc:7443', 'DISPLAY1', [], 'client-a'), { mode: 'actual' });
    assert.deepEqual(loadSavedView('mypc:7443', 'DISPLAY1', [], 'client-b'), { mode: 'fit' });
    assert.equal(loadSavedView('minipc:7443', 'DISPLAY1', [], 'client-a'), null);
  });
});
