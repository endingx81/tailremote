import test from 'node:test';
import assert from 'node:assert/strict';
import { inputSender, installInput } from '../web/input.js';
import { trackpadGain } from '../web/input-touch.js';
import { installMobileUI } from '../web/mobile-ui.js';

function createStageHarness(extraOpts = {}) {
  const listeners = new Map();
  const add = (map, type, fn) => {
    if (!map.has(type)) map.set(type, new Set());
    map.get(type).add(fn);
  };
  const emit = (map, type, event) => {
    for (const fn of map.get(type) ?? []) fn(event);
  };

  const windowListeners = new Map();
  globalThis.window = {
    innerWidth: 1280,
    innerHeight: 720,
    addEventListener: (type, fn) => add(windowListeners, type, fn),
    removeEventListener() {},
  };
  globalThis.document = {
    hidden: false,
    activeElement: null,
    getElementById: () => null,
    addEventListener() {},
    removeEventListener() {},
  };
  globalThis.requestAnimationFrame = (cb) => setTimeout(cb, 0);
  globalThis.cancelAnimationFrame = (id) => clearTimeout(id);

  const stage = {
    style: {},
    classList: { toggle() {}, add() {}, remove() {} },
    addEventListener: (type, fn) => add(listeners, type, fn),
    removeEventListener() {},
    setPointerCapture() {},
    releasePointerCapture() {},
    hasPointerCapture: () => false,
    focus() {},
    contains: () => false,
    getBoundingClientRect: () => ({ left: 0, top: 0, width: 1280, height: 720 }),
  };

  const sent = [];
  const input = installInput({
    stage,
    zoom: {
      frame: { left: 0, top: 0, width: 1280, height: 720 },
      viewport: { left: 0, top: 0, right: 1280, bottom: 720, width: 1280, height: 720 },
      scale: 1,
      isZoomed: false,
      view: { scale: 1, frame: { left: 0, top: 0, width: 1280, height: 720 } },
      clientToRemote: () => ({ x: 0.5, y: 0.5 }),
      clientToFrame: () => ({ x: 0.5, y: 0.5 }),
    },
    touchViewer: false,
    touchCursor: null,
    softKeyboard: { addEventListener() {}, focus() {}, blur() {}, value: '' },
    send: (msg) => sent.push(msg),
    mode: () => 'direct',
    ...extraOpts,
  });

  function dispatchKey(type, props) {
    let prevented = false;
    const event = {
      type,
      code: '',
      key: '',
      keyCode: 0,
      isComposing: false,
      repeat: false,
      shiftKey: false,
      ctrlKey: false,
      altKey: false,
      metaKey: false,
      preventDefault() { prevented = true; },
      ...props,
    };
    emit(listeners, type, event);
    return { prevented };
  }

  function dispatchPaste() {
    globalThis.document.activeElement = stage;
    emit(windowListeners, 'paste', {
      preventDefault() {},
      clipboardData: { files: [], items: [], getData: () => '' },
    });
  }

  function dispatchStage(type, props = {}) {
    let prevented = false;
    const event = {
      type,
      target: stage,
      clientX: 640,
      clientY: 360,
      button: 0,
      detail: 1,
      shiftKey: false,
      ctrlKey: false,
      altKey: false,
      metaKey: false,
      preventDefault() { prevented = true; },
      ...props,
    };
    emit(listeners, type, event);
    return { prevented };
  }

  function dispatchWindow(type, props = {}) {
    let prevented = false;
    const event = {
      type,
      target: stage,
      clientX: 640,
      clientY: 360,
      button: 0,
      detail: 1,
      shiftKey: false,
      ctrlKey: false,
      altKey: false,
      metaKey: false,
      preventDefault() { prevented = true; },
      ...props,
    };
    emit(windowListeners, type, event);
    return { prevented };
  }

  return { sent, input, stage, dispatchKey, dispatchPaste, dispatchStage, dispatchWindow };
}

test('hardwareKey forwards Chromium dead keys (keyCode 229, key === "Dead")', () => {
  const { sent, dispatchKey } = createStageHarness();

  const down = dispatchKey('keydown', { code: 'Quote', key: 'Dead', keyCode: 229, isComposing: false });
  const up = dispatchKey('keyup', { code: 'Quote', key: 'Dead', keyCode: 229, isComposing: false });

  assert.equal(down.prevented, true);
  assert.equal(up.prevented, true);
  assert.deepEqual(sent.map((e) => [e.type, e.action, e.code]), [
    ['key', 'down', 'Quote'],
    ['key', 'up', 'Quote'],
  ]);
});

test('hardwareKey drops CJK IME Process/isComposing keydowns but never drops held keyup', () => {
  const { sent, dispatchKey } = createStageHarness();

  // IME Process keydown is ignored
  dispatchKey('keydown', { code: 'KeyA', key: 'Process', keyCode: 229, isComposing: false });
  // isComposing keydown is ignored
  dispatchKey('keydown', { code: 'KeyB', key: 'b', keyCode: 66, isComposing: true });
  assert.equal(sent.length, 0);

  // Press normally, then release while keyCode===229 / isComposing===true -> must still send keyup
  dispatchKey('keydown', { code: 'Quote', key: 'Dead', keyCode: 229, isComposing: false });
  dispatchKey('keyup', { code: 'Quote', key: 'Process', keyCode: 229, isComposing: true });

  assert.deepEqual(sent.map((e) => [e.type, e.action, e.code]), [
    ['key', 'down', 'Quote'],
    ['key', 'up', 'Quote'],
  ]);
});

test('trackpadGain scales smoothly by frame width while preserving micro-move precision', () => {
  // Portrait phone (<= 450px): always 1.0 regardless of swipe speed
  assert.equal(trackpadGain(390, 0), 1);
  assert.equal(trackpadGain(390, 2), 1);
  assert.equal(trackpadGain(390, 15), 1);
  assert.equal(trackpadGain(450, 20), 1);

  // Large screen / zoomed (1100px): micro-move stays 1.0, fast swipe reaches 1.45
  assert.equal(trackpadGain(1100, 2), 1);
  assert.equal(trackpadGain(1100, 3), 1);
  assert.equal(trackpadGain(1100, 15), 1.45);
  assert.equal(trackpadGain(1600, 20), 1.45);

  // Mid-size screen (775px): fast swipe hits midpoint 1.225
  assert.equal(trackpadGain(775, 15), 1.225);

  // Zero delta and non-finite inputs: 1.0 and never NaN
  assert.equal(trackpadGain(1100, 0), 1);
  assert.equal(trackpadGain(NaN, 0), 1);
  assert.equal(trackpadGain(390, NaN), 1);
});

test('dragTrackpad moves cursor and emits pointer move with held button state', () => {
  const { sent, input } = createStageHarness();

  input.mouseButtonDown(0);
  input.dragTrackpad(10, 5);
  input.mouseButtonUp(0);

  assert.deepEqual(
    sent.map((e) => [e.type, e.action, e.buttons]),
    [
      ['pointer', 'down', 1],
      ['pointer', 'move', 1],
      ['pointer', 'up', 0],
    ],
  );
  assert.ok(sent[1].x > sent[0].x);
  assert.ok(sent[1].y > sent[0].y);
});

test('mouse dock button hold-and-slide enforces 3px deadzone and drags smoothly', () => {
  function makeButton(mouseBtn) {
    const listeners = new Map();
    const classes = new Set();
    const captured = new Set();
    return {
      dataset: { mouseBtn: String(mouseBtn) },
      classList: {
        add: (c) => classes.add(c),
        remove: (c) => classes.delete(c),
        contains: (c) => classes.has(c),
      },
      setPointerCapture: (id) => captured.add(id),
      releasePointerCapture: (id) => captured.delete(id),
      hasPointerCapture: (id) => captured.has(id),
      addEventListener(type, fn) {
        if (!listeners.has(type)) listeners.set(type, []);
        listeners.get(type).push(fn);
      },
      dispatch(type, props) {
        const event = { preventDefault() {}, stopPropagation() {}, ...props };
        for (const fn of listeners.get(type) ?? []) fn(event);
      },
    };
  }

  const leftBtn = makeButton(0);
  const rightBtn = makeButton(2);
  const dockClasses = new Set();
  const dockProps = new Map();
  const dockStyle = {
    transform: '',
    transition: '',
    setProperty: (k, v) => dockProps.set(k, v),
  };
  const noopEl = {
    hidden: true,
    style: { setProperty() {} },
    setAttribute() {},
    addEventListener() {},
    querySelectorAll: () => [],
  };
  const byId = {
    mouseDock: {
      ...noopEl,
      style: dockStyle,
      classList: {
        add: (c) => dockClasses.add(c),
        remove: (c) => dockClasses.delete(c),
        contains: (c) => dockClasses.has(c),
      },
      querySelectorAll: () => [leftBtn, rightBtn],
    },
    dockKeyboard: { ...noopEl },
    mouseButton: { ...noopEl },
    keyBar: { ...noopEl },
    softKeyboard: { ...noopEl },
    keyboardButton: { ...noopEl },
  };
  globalThis.window = { innerWidth: 390, innerHeight: 844, addEventListener() {}, removeEventListener() {} };
  globalThis.document = { getElementById: (id) => byId[id] ?? null };

  const calls = [];
  installMobileUI({
    touchViewer: true,
    zoom: {},
    input: {
      mouseButtonDown: (code) => calls.push(['down', code]),
      mouseButtonUp: (code) => calls.push(['up', code]),
      dragTrackpad: (dx, dy) => calls.push(['drag', dx, dy]),
      showCursor() {},
      syncCursor() {},
      isSoftKeyboardOpen: () => false,
      openSoftKeyboard() {},
      closeSoftKeyboard() {},
    },
    getHost: () => null,
    getPrefs: () => ({ touch: 'trackpad' }),
    save() {},
    closePanel() {},
  });

  // Normal click with <3px jitter never calls dragTrackpad or drifts mouseDock
  leftBtn.dispatch('pointerdown', { pointerId: 1, clientX: 100, clientY: 200 });
  leftBtn.dispatch('pointermove', { pointerId: 1, clientX: 102, clientY: 201 }); // hypot ~2.24 < 3
  leftBtn.dispatch('pointerup', { pointerId: 1, clientX: 102, clientY: 201 });
  assert.deepEqual(calls, [
    ['down', 0],
    ['up', 0],
  ]);
  assert.equal(dockClasses.has('dragging'), false);
  assert.equal(dockStyle.transform, '');

  // Hold-and-slide >=3px drags incrementally, applies bounded rubber-band drift, and springs back on release
  calls.length = 0;
  rightBtn.dispatch('pointerdown', { pointerId: 7, clientX: 50, clientY: 50 });
  rightBtn.dispatch('pointermove', { pointerId: 99, clientX: 90, clientY: 90 });
  rightBtn.dispatch('pointermove', { pointerId: 7, clientX: 53, clientY: 54 }); // hypot 5 >= 3
  assert.equal(dockClasses.has('dragging'), true);
  assert.equal(dockStyle.transition, 'none');
  rightBtn.dispatch('pointermove', { pointerId: 7, clientX: 60, clientY: 52 });
  const txUp = parseFloat(dockProps.get('--dock-tx'));
  const tyDown = parseFloat(dockProps.get('--dock-ty'));
  assert.ok(txUp > 0 && txUp <= 14);
  assert.ok(tyDown > 0 && tyDown <= 2);
  rightBtn.dispatch('pointermove', { pointerId: 7, clientX: -500, clientY: -500 }); // extreme drag bounded
  assert.ok(Math.abs(parseFloat(dockProps.get('--dock-tx'))) <= 14);
  assert.ok(parseFloat(dockProps.get('--dock-ty')) >= -6 && parseFloat(dockProps.get('--dock-ty')) < 0);
  rightBtn.dispatch('pointercancel', { pointerId: 7 });
  assert.equal(dockClasses.has('dragging'), false);
  assert.equal(dockProps.get('--dock-tx'), '0px');
  assert.equal(dockProps.get('--dock-ty'), '0px');
  assert.equal(dockStyle.transition, 'transform 0.28s cubic-bezier(0.22, 1, 0.36, 1)');
  assert.equal(dockStyle.transform, '');
  rightBtn.dispatch('pointermove', { pointerId: 7, clientX: 70, clientY: 60 }); // after release: ignored
  assert.deepEqual(calls, [
    ['down', 2],
    ['drag', 3, 4],
    ['drag', 7, -2],
    ['drag', -560, -552],
    ['up', 2],
  ]);
});

test('hardwareKey triggers clipboard sync for Ctrl+Shift+C/V and ignores Meta+Shift+C/V', async () => {
  let pasteCount = 0;
  let copyCount = 0;
  const { dispatchKey, dispatchPaste } = createStageHarness({
    onBeforePaste: async () => { pasteCount++; },
    onRemoteClipboardAction: async () => { copyCount++; },
  });

  dispatchKey('keydown', { code: 'KeyV', ctrlKey: true, shiftKey: true });
  dispatchPaste();
  dispatchKey('keydown', { code: 'KeyC', ctrlKey: true, shiftKey: true });
  dispatchKey('keydown', { code: 'KeyX', ctrlKey: true, shiftKey: true });
  dispatchKey('keydown', { code: 'KeyV', metaKey: true, shiftKey: true });
  dispatchKey('keydown', { code: 'KeyC', metaKey: true, shiftKey: true });
  dispatchKey('keydown', { code: 'KeyV', ctrlKey: true, altKey: true });
  dispatchKey('keydown', { code: 'KeyC', ctrlKey: true, altKey: true });
  dispatchKey('keydown', { code: 'KeyV', metaKey: true });
  dispatchPaste();
  dispatchKey('keydown', { code: 'KeyC', metaKey: true });

  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(pasteCount, 2);
  assert.equal(copyCount, 3);
});

test('releaseAll cancels pending paced moves, wheels, and settle timers on inputSender', async () => {
  const relFrames = [];
  const unrelFrames = [];
  const channel = {
    readyState: 'open',
    bufferedAmount: 0,
    send(data) {
      relFrames.push(new Uint8Array(data.slice ? data.slice(0) : data));
    },
  };
  const mouseChannel = {
    readyState: 'open',
    bufferedAmount: 0,
    send(data) {
      unrelFrames.push(new Uint8Array(data.slice ? data.slice(0) : data));
    },
  };
  const sender = inputSender(channel, mouseChannel);
  const { input } = createStageHarness({ send: sender });

  sender({ type: 'pointer', action: 'move', button: 0, buttons: 0, x: 0.2, y: 0.2, modifiers: 0 });
  sender({ type: 'pointer', action: 'move', button: 0, buttons: 0, x: 0.205, y: 0.205, modifiers: 0 });
  channel.bufferedAmount = 64;
  sender({ type: 'wheel', x: 0.2, y: 0.2, dx: 0, dy: 20, modifiers: 0 });
  assert.equal(unrelFrames.length, 1);
  assert.equal(relFrames.length, 1);
  assert.equal(relFrames[0][0], 0x01);

  input.releaseAll({ cancelPaste: true });
  channel.bufferedAmount = 0;
  channel.onbufferedamountlow?.();
  mouseChannel.onbufferedamountlow?.();
  await new Promise((resolve) => setTimeout(resolve, 20));

  assert.equal(unrelFrames.length, 1);
  assert.equal(relFrames.length, 1);
});

test('releaseAll cancels pending sender timers through production wrapper callback', async () => {
  const relFrames = [];
  const unrelFrames = [];
  const channel = {
    readyState: 'open',
    bufferedAmount: 0,
    send(data) {
      relFrames.push(new Uint8Array(data.slice ? data.slice(0) : data));
    },
  };
  const mouseChannel = {
    readyState: 'open',
    bufferedAmount: 0,
    send(data) {
      unrelFrames.push(new Uint8Array(data.slice ? data.slice(0) : data));
    },
  };
  const current = { sendInput: inputSender(channel, mouseChannel) };
  const { input } = createStageHarness({
    send: (data) => current?.sendInput(data) ?? false,
    cancelPending: () => current?.sendInput.cancelPending?.(),
  });

  current.sendInput({ type: 'pointer', action: 'move', button: 0, buttons: 0, x: 0.2, y: 0.2, modifiers: 0 });
  current.sendInput({ type: 'pointer', action: 'move', button: 0, buttons: 0, x: 0.205, y: 0.205, modifiers: 0 });
  channel.bufferedAmount = 64;
  current.sendInput({ type: 'wheel', x: 0.2, y: 0.2, dx: 0, dy: 20, modifiers: 0 });
  assert.equal(unrelFrames.length, 1);
  assert.equal(relFrames.length, 1);
  assert.equal(relFrames[0][0], 0x01);

  input.releaseAll({ cancelPaste: true });
  channel.bufferedAmount = 0;
  channel.onbufferedamountlow?.();
  mouseChannel.onbufferedamountlow?.();
  await new Promise((resolve) => setTimeout(resolve, 20));

  assert.equal(unrelFrames.length, 1);
  assert.equal(relFrames.length, 1);
});

test('only the active reliable channel releases latched modifiers on close', () => {
  const previous = new EventTarget();
  const current = new EventTarget();
  current.readyState = 'open';
  current.send = () => {};
  inputSender(previous);
  const { input } = createStageHarness({ send: inputSender(current) });

  input.toggleModifier('ShiftLeft');
  previous.dispatchEvent(new Event('close'));
  assert.equal(input.hasModifier('ShiftLeft'), true);

  current.readyState = 'closed';
  current.dispatchEvent(new Event('close'));
  assert.equal(input.hasModifier('ShiftLeft'), false);
});

test('mouse side buttons (3/4) cancel browser navigation and emit paired down/up events', () => {
  const { sent, dispatchStage, dispatchWindow } = createStageHarness();

  for (const [button, bit] of [[3, 8], [4, 16]]) {
    sent.length = 0;
    const down = dispatchStage('mousedown', { button, clientX: 640, clientY: 360 });
    const up = dispatchWindow('mouseup', { button, clientX: 640, clientY: 360 });
    const aux = dispatchStage('auxclick', { button });

    assert.equal(down.prevented, true);
    assert.equal(up.prevented, true);
    assert.equal(aux.prevented, true);
    assert.deepEqual(sent.map((e) => [e.type, e.action, e.button, e.buttons]), [
      ['pointer', 'down', button, bit],
      ['pointer', 'up', button, 0],
    ]);
  }
});

test('mouse side buttons handle outside-viewport release, letterbox, blur/close, and out-of-range', () => {
  const { sent, input, dispatchStage, dispatchWindow } = createStageHarness({
    zoom: {
      frame: { left: 100, top: 0, width: 1080, height: 720 },
      viewport: { left: 0, top: 0, right: 1280, bottom: 720, width: 1280, height: 720 },
      scale: 1,
      isZoomed: false,
      view: { scale: 1, frame: { left: 100, top: 0, width: 1080, height: 720 } },
      clientToRemote: () => ({ x: 0.5, y: 0.5 }),
      clientToFrame: () => ({ x: 0.5, y: 0.5 }),
    },
  });

  // Letterbox press inside stage cancels navigation without emitting remote event
  const letterbox = dispatchStage('mousedown', { button: 3, clientX: 10, clientY: 360 });
  assert.equal(letterbox.prevented, true);
  assert.equal(sent.length, 0);

  // Outside-viewport release still cancels navigation and releases held side button
  const down = dispatchStage('mousedown', { button: 3, clientX: 640, clientY: 360 });
  const outsideUp = dispatchWindow('mouseup', { button: 3, clientX: 2000, clientY: 360, target: {} });
  assert.equal(down.prevented, true);
  assert.equal(outsideUp.prevented, true);
  assert.deepEqual(sent.map((e) => [e.action, e.button, e.buttons]), [
    ['down', 3, 8],
    ['up', 3, 0],
  ]);

  // Blur releases held button 4; stray mouseup on stage cancels navigation without duplicate up
  sent.length = 0;
  dispatchStage('mousedown', { button: 4, clientX: 640, clientY: 360 });
  dispatchWindow('blur');
  const strayUp = dispatchWindow('mouseup', { button: 4, clientX: 640, clientY: 360 });
  assert.equal(strayUp.prevented, true);
  assert.deepEqual(sent.map((e) => [e.action, e.button, e.buttons]), [
    ['down', 4, 16],
    ['up', 4, 0],
  ]);

  // Out-of-range buttons are ignored
  sent.length = 0;
  assert.equal(dispatchStage('mousedown', { button: -1 }).prevented, false);
  assert.equal(dispatchStage('mousedown', { button: 5 }).prevented, false);
  input.mouseButtonDown(-1);
  input.mouseButtonDown(5);
  assert.equal(sent.length, 0);

  // Channel close clears held side-button state; stray mouseup cancels navigation cleanly
  const channel = new EventTarget();
  channel.readyState = 'open';
  const closeSent = [];
  channel.send = (d) => closeSent.push(d);
  const closedHarness = createStageHarness({ send: inputSender(channel) });
  closedHarness.dispatchStage('mousedown', { button: 3, clientX: 640, clientY: 360 });
  const countBeforeClose = closeSent.length;
  channel.readyState = 'closed';
  channel.dispatchEvent(new Event('close'));
  const postCloseUp = closedHarness.dispatchWindow('mouseup', { button: 3, clientX: 640, clientY: 360 });
  assert.equal(postCloseUp.prevented, true);
  assert.equal(closeSent.length, countBeforeClose);
});
