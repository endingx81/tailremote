import test from 'node:test';
import assert from 'node:assert/strict';

import {
  clearSavedResolution,
  currentDisplayResolution,
  loadSavedResolution,
  resolutionAliases,
  resolutionMatches,
  resolutionVerifyDecision,
  RESOLUTION_VERIFY,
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

test('saved resolution survives a display id change via aliases', () => {
  const prev = Object.getOwnPropertyDescriptor(globalThis, 'localStorage');
  Object.defineProperty(globalThis, 'localStorage', {
    configurable: true,
    value: createMemoryStorage(),
  });
  try {
    // Set on a virtual display that later comes back with a new id.
    saveResolution('mypc:7443', 'DISPLAY2', { width: 1920, height: 1080 }, ['virtual']);
    assert.deepEqual(
      loadSavedResolution('mypc:7443', 'DISPLAY3', ['virtual']),
      { width: 1920, height: 1080, hiDPI: false },
    );
    // Exact id still wins over the alias.
    saveResolution('mypc:7443', 'DISPLAY3', { width: 2560, height: 1440 }, ['virtual']);
    assert.deepEqual(
      loadSavedResolution('mypc:7443', 'DISPLAY3', ['virtual']),
      { width: 2560, height: 1440, hiDPI: false },
    );
    // 'last' fallback covers a renumbered primary display.
    assert.deepEqual(
      loadSavedResolution('mypc:7443', 'DISPLAY1', ['last']),
      { width: 2560, height: 1440, hiDPI: false },
    );
    // Restore clears exact, alias and last entries.
    clearSavedResolution('mypc:7443', 'DISPLAY3', ['virtual']);
    assert.equal(loadSavedResolution('mypc:7443', 'DISPLAY3', ['virtual', 'last']), null);
    // A different resolution saved under an old id is a separate entry.
    assert.deepEqual(loadSavedResolution('mypc:7443', 'DISPLAY2'),
      { width: 1920, height: 1080, hiDPI: false });
  } finally {
    if (prev) Object.defineProperty(globalThis, 'localStorage', prev);
    else delete globalThis.localStorage;
  }
});

test('resolutionAliases and currentDisplayResolution', () => {
  assert.deepEqual(resolutionAliases({ isVirtual: true }), ['virtual']);
  assert.deepEqual(resolutionAliases({ isVirtual: false }), []);
  assert.deepEqual(resolutionAliases(null), []);
  assert.deepEqual(
    currentDisplayResolution({ pixelWidth: 2560, pixelHeight: 1440 }, 'windows'),
    { width: 2560, height: 1440, hiDPI: false },
  );
  assert.deepEqual(
    currentDisplayResolution(
      { width: 1512, height: 982, pixelWidth: 3024, pixelHeight: 1964 }, 'macos'),
    { width: 1512, height: 982, hiDPI: true },
  );
  assert.equal(currentDisplayResolution(null, 'windows'), null);
});

test('verify loop survives host idle restore racing a slow reconnect', () => {
  // Timeline (ms): saved mode applied at t=0 before any session exists.
  // Host idle restore fires at t=3500 (3s after it first saw no
  // sessions). The new session only registers/connects at t=8000.
  // The old single check at t=4000 either saw a match before the
  // restore or re-applied before the session existed; both ended with
  // the mode reverted. The loop must keep going until match+connected.
  let hostMatches = true;   // applied at t=0
  let restored = false;
  const decisions = [];
  for (let attempt = 0; ; attempt++) {
    const elapsedMs = (attempt + 1) * RESOLUTION_VERIFY.intervalMs;
    if (elapsedMs >= 3500 && !restored) { hostMatches = false; restored = true; }
    const connected = elapsedMs >= 8000;
    const decision = resolutionVerifyDecision({ elapsedMs, connected, matches: hostMatches });
    decisions.push([elapsedMs, decision]);
    if (decision === 'done' || decision === 'give-up') break;
    if (decision === 'reapply') hostMatches = true;  // POST /mode succeeded
    assert.ok(attempt < 20, 'loop must terminate');
  }
  // t=2000 match but no session yet: keep waiting, do not finish.
  assert.deepEqual(decisions[0], [2000, 'wait']);
  // After the restore reverted it, re-apply; finish only once the
  // session is connected and the mode matches.
  assert.ok(decisions.some(([, d]) => d === 'reapply'));
  assert.deepEqual(decisions.at(-1), [8000, 'done']);
});

test('verify loop gives up instead of spamming a rejecting host', () => {
  assert.equal(
    resolutionVerifyDecision({ elapsedMs: RESOLUTION_VERIFY.maxMs, connected: true, matches: false }),
    'give-up',
  );
  assert.equal(
    resolutionVerifyDecision({ elapsedMs: 2000, connected: true, matches: true }),
    'done',
  );
  assert.equal(
    resolutionVerifyDecision({ elapsedMs: 2000, connected: false, matches: false }),
    'reapply',
  );
});

test('saved resolution is keyed by connecting client + target', () => {
  const prev = Object.getOwnPropertyDescriptor(globalThis, 'localStorage');
  const storage = createMemoryStorage();
  Object.defineProperty(globalThis, 'localStorage', {
    configurable: true,
    value: storage,
  });
  try {
    // Client A chooses 2560x1440 for mypc; client B (its own screen)
    // chooses 1920x1080 for the same target. Entries must not collide:
    // the preference belongs to the connecting computer.
    saveResolution('mypc:7443', 'DISPLAY1', { width: 2560, height: 1440 }, [], 'client-a');
    saveResolution('mypc:7443', 'DISPLAY1', { width: 1920, height: 1080 }, [], 'client-b');
    assert.deepEqual(loadSavedResolution('mypc:7443', 'DISPLAY1', [], 'client-a'),
      { width: 2560, height: 1440, hiDPI: false });
    assert.deepEqual(loadSavedResolution('mypc:7443', 'DISPLAY1', [], 'client-b'),
      { width: 1920, height: 1080, hiDPI: false });
    // Same client, other target: separate entry.
    assert.equal(loadSavedResolution('minipc:7443', 'DISPLAY1', [], 'client-a'), null);
    // The stored key names the client explicitly.
    const stored = JSON.parse(storage.getItem('tailremote.fork.resolutions'));
    assert.ok(Object.keys(stored).some((k) =>
      k === 'client:client-a|target:mypc:7443|display:DISPLAY1'));
    // Clearing client A's entry leaves client B's untouched.
    clearSavedResolution('mypc:7443', 'DISPLAY1', [], 'client-a');
    assert.equal(loadSavedResolution('mypc:7443', 'DISPLAY1', [], 'client-a'), null);
    assert.deepEqual(loadSavedResolution('mypc:7443', 'DISPLAY1', [], 'client-b'),
      { width: 1920, height: 1080, hiDPI: false });
  } finally {
    if (prev) Object.defineProperty(globalThis, 'localStorage', prev);
    else delete globalThis.localStorage;
  }
});

test('legacy pre-client-key entries still load on this client', () => {
  const prev = Object.getOwnPropertyDescriptor(globalThis, 'localStorage');
  const storage = createMemoryStorage();
  storage.setItem('tailremote.fork.resolutions', JSON.stringify({
    'mypc:7443|DISPLAY1': { width: 1600, height: 900, hiDPI: false },
  }));
  Object.defineProperty(globalThis, 'localStorage', {
    configurable: true,
    value: storage,
  });
  try {
    assert.deepEqual(loadSavedResolution('mypc:7443', 'DISPLAY1', [], 'client-a'),
      { width: 1600, height: 900, hiDPI: false });
    // Saving migrates the entry to the client key.
    saveResolution('mypc:7443', 'DISPLAY1', { width: 1600, height: 900 }, [], 'client-a');
    const stored = JSON.parse(storage.getItem('tailremote.fork.resolutions'));
    assert.equal('mypc:7443|DISPLAY1' in stored, false);
    assert.ok('client:client-a|target:mypc:7443|display:DISPLAY1' in stored);
  } finally {
    if (prev) Object.defineProperty(globalThis, 'localStorage', prev);
    else delete globalThis.localStorage;
  }
});
