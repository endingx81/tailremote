import test from 'node:test';
import assert from 'node:assert/strict';

import { createPresentationWatchdog } from '../web/presentation-watchdog.js';

const flush = () => new Promise((resolve) => setImmediate(resolve));

function makeHarness({
  hasRvfc = true,
  suppressed = false,
  visibilityState = 'visible',
  paused = false,
  framesDecodedSeq = [],
} = {}) {
  let nextRvfcId = 1;
  const rvfcCallbacks = new Map();
  const cancelledRvfc = [];
  let nextRafId = 1;
  const rafCallbacks = new Map();
  const cancelledRaf = [];

  const stream = { id: 'stream-1' };
  const video = {
    srcObject: stream,
    paused,
  };
  if (hasRvfc) {
    video.requestVideoFrameCallback = (cb) => {
      const id = nextRvfcId++;
      rvfcCallbacks.set(id, cb);
      return id;
    };
    video.cancelVideoFrameCallback = (id) => {
      cancelledRvfc.push(id);
      rvfcCallbacks.delete(id);
    };
  }

  let active = true;
  let vis = visibilityState;
  let sup = suppressed;
  let diagIdx = 0;
  let resumeCalls = 0;
  let keyframeCalls = 0;
  let reconnectCalls = 0;

  const watchdog = createPresentationWatchdog({
    video,
    isSessionActive: () => active,
    isSuppressed: () => sup,
    readDiag: async () => {
      const val = framesDecodedSeq[Math.min(diagIdx, framesDecodedSeq.length - 1)];
      diagIdx++;
      return val === null ? null : { framesDecoded: val };
    },
    onResumeVideo: () => { resumeCalls++; },
    onRequestKeyframe: () => { keyframeCalls++; },
    onReconnect: () => { reconnectCalls++; },
    getVisibilityState: () => vis,
    scheduleFrame: (cb) => {
      const id = nextRafId++;
      rafCallbacks.set(id, cb);
      return id;
    },
    cancelFrame: (id) => {
      cancelledRaf.push(id);
      rafCallbacks.delete(id);
    },
  });

  const emitPresentedFrame = () => {
    const entries = [...rvfcCallbacks.entries()];
    rvfcCallbacks.clear();
    for (const [, cb] of entries) cb();
  };

  const flushRaf = () => {
    const entries = [...rafCallbacks.entries()];
    rafCallbacks.clear();
    for (const [, cb] of entries) cb();
  };

  return {
    watchdog,
    video,
    stream,
    rvfcCallbacks,
    cancelledRvfc,
    rafCallbacks,
    cancelledRaf,
    emitPresentedFrame,
    flushRaf,
    setActive: (v) => { active = v; },
    setVisibility: (v) => { vis = v; },
    setSuppressed: (v) => { sup = v; },
    get resumeCalls() { return resumeCalls; },
    get keyframeCalls() { return keyframeCalls; },
    get reconnectCalls() { return reconnectCalls; },
  };
}

test('static desktop and sub-threshold decoded deltas never trigger recovery', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  try {
    const h = makeHarness({ framesDecodedSeq: [50, 50, 50, 55, 64, 64] });
    h.watchdog.start();
    for (let i = 0; i < 6; i++) {
      t.mock.timers.tick(3000);
      await flush();
    }
    assert.equal(h.keyframeCalls, 0);
    assert.equal(h.resumeCalls, 0);
    assert.equal(h.reconnectCalls, 0);
    assert.equal(h.video.srcObject, h.stream);
    h.watchdog.stop();
  } finally {
    t.mock.timers.reset();
  }
});

test('normal playback with advancing presented frames never triggers recovery', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  try {
    const h = makeHarness({ framesDecodedSeq: [10, 40, 70, 100] });
    h.watchdog.start();
    for (let i = 0; i < 4; i++) {
      h.emitPresentedFrame();
      t.mock.timers.tick(3000);
      await flush();
    }
    assert.equal(h.keyframeCalls, 0);
    assert.equal(h.resumeCalls, 0);
    assert.equal(h.reconnectCalls, 0);
    h.watchdog.stop();
  } finally {
    t.mock.timers.reset();
  }
});

test('stalled presentation triggers Stage 1 rebind and resets stage when frames resume', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  try {
    const h = makeHarness({ framesDecodedSeq: [100, 130, 160, 190] });
    h.watchdog.start();

    // Baseline tick
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h.keyframeCalls, 0);

    // Stall detected: deltaDecoded=30, deltaPresented=0 -> Stage 1
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h.video.srcObject, null);
    assert.equal(h.keyframeCalls, 1);
    assert.equal(h.reconnectCalls, 0);
    assert.equal(h.rafCallbacks.size, 1);

    h.flushRaf();
    assert.equal(h.video.srcObject, h.stream);
    assert.equal(h.resumeCalls, 1);
    assert.equal(h.rvfcCallbacks.size, 1);

    // Presentation resumes -> resets stage back to 0
    h.emitPresentedFrame();
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h.reconnectCalls, 0);

    // Subsequent stall triggers Stage 1 again instead of jumping to Stage 2
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h.keyframeCalls, 2);
    assert.equal(h.reconnectCalls, 0);
    h.flushRaf();
    assert.equal(h.resumeCalls, 2);

    h.watchdog.stop();
  } finally {
    t.mock.timers.reset();
  }
});

test('persistent stall after Stage 1 rebind escalates once to Stage 2 reconnect and stops', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  try {
    const h = makeHarness({ framesDecodedSeq: [100, 130, 160, 190, 220] });
    h.watchdog.start();

    // Baseline tick
    t.mock.timers.tick(3000);
    await flush();

    // Stage 1 rebind
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h.keyframeCalls, 1);
    assert.equal(h.reconnectCalls, 0);
    // Transient pause emitted while srcObject is null must not reset stage
    h.watchdog.onPause();
    h.flushRaf();
    assert.equal(h.video.srcObject, h.stream);

    // Stage 2 escalation when stall persists
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h.reconnectCalls, 1);
    assert.equal(h.rvfcCallbacks.size, 0);
    assert.ok(h.cancelledRvfc.length > 0);

    // Further ticks must not loop
    t.mock.timers.tick(9000);
    await flush();
    assert.equal(h.reconnectCalls, 1);
    assert.equal(h.keyframeCalls, 1);
  } finally {
    t.mock.timers.reset();
  }
});

test('background visibility, paused video, and suppression reset baseline without false triggers', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  try {
    const h = makeHarness({ framesDecodedSeq: [10, 50, 90, 130] });
    h.watchdog.start();

    // Baseline tick at decoded=10
    t.mock.timers.tick(3000);
    await flush();

    // Backgrounded during tick -> baseline resets
    h.setVisibility('hidden');
    t.mock.timers.tick(3000);
    await flush();
    h.setVisibility('visible');

    // First tick after returning establishes a fresh baseline (decoded=50), must not trigger
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h.keyframeCalls, 0);

    // Paused resets baseline
    h.video.paused = true;
    h.watchdog.onPause();
    t.mock.timers.tick(3000);
    await flush();
    h.video.paused = false;

    // Suppressed resets baseline
    h.setSuppressed(true);
    t.mock.timers.tick(3000);
    await flush();
    h.setSuppressed(false);

    // First eligible tick after suppression re-baselines without triggering
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h.keyframeCalls, 0);
    assert.equal(h.reconnectCalls, 0);

    h.watchdog.stop();
  } finally {
    t.mock.timers.reset();
  }
});

test('visibilitychange to hidden during Stage 1 rAF window always restores video.srcObject', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  try {
    // Case 1: reset() fires on visibilitychange -> hidden before rAF runs
    const h1 = makeHarness({ framesDecodedSeq: [10, 35, 60] });
    h1.watchdog.start();
    t.mock.timers.tick(3000);
    await flush();
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h1.video.srcObject, null);
    assert.equal(h1.rafCallbacks.size, 1);

    h1.setVisibility('hidden');
    h1.watchdog.reset();
    assert.equal(h1.video.srcObject, h1.stream);
    assert.equal(h1.rafCallbacks.size, 0);
    assert.ok(h1.cancelledRaf.length > 0);
    assert.equal(h1.resumeCalls, 0);
    h1.watchdog.stop();

    // Case 2: visibility flips to hidden before rAF executes without prior reset()
    const h2 = makeHarness({ framesDecodedSeq: [10, 35, 60] });
    h2.watchdog.start();
    t.mock.timers.tick(3000);
    await flush();
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h2.video.srcObject, null);
    assert.equal(h2.rafCallbacks.size, 1);

    h2.setVisibility('hidden');
    h2.flushRaf();
    assert.equal(h2.video.srcObject, h2.stream);
    assert.equal(h2.resumeCalls, 0);
    assert.equal(h2.rvfcCallbacks.size, 0);
    h2.watchdog.stop();
  } finally {
    t.mock.timers.reset();
  }
});

test('stop cancels pending rVFC, timer, and in-flight Stage 1 rebind', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  try {
    const h = makeHarness({ framesDecodedSeq: [0, 25, 50] });
    h.watchdog.start();
    assert.equal(h.rvfcCallbacks.size, 1);

    t.mock.timers.tick(3000);
    await flush();
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(h.video.srcObject, null);
    assert.equal(h.rafCallbacks.size, 1);

    h.watchdog.stop();
    assert.equal(h.rvfcCallbacks.size, 0);
    assert.equal(h.rafCallbacks.size, 0);
    assert.ok(h.cancelledRaf.length > 0);
    assert.equal(h.video.srcObject, null);

    t.mock.timers.tick(6000);
    await flush();
    assert.equal(h.reconnectCalls, 0);
  } finally {
    t.mock.timers.reset();
  }
});

test('browsers without requestVideoFrameCallback are a clean no-op', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  try {
    const h = makeHarness({ hasRvfc: false, framesDecodedSeq: [0, 30, 60] });
    h.watchdog.start();
    t.mock.timers.tick(9000);
    await flush();
    assert.equal(h.keyframeCalls, 0);
    assert.equal(h.reconnectCalls, 0);
    h.watchdog.stop();
  } finally {
    t.mock.timers.reset();
  }
});

test('initSession wires presentation watchdog for Stage 1 rebind, Stage 2 reconnect, and teardown', async (t) => {
  const prevDoc = globalThis.document;
  const prevWin = globalThis.window;
  const prevFetch = globalThis.fetch;
  const prevMediaStream = globalThis.MediaStream;
  const prevRtcPeerConnection = globalThis.RTCPeerConnection;
  const prevRtpReceiver = globalThis.RTCRtpReceiver;
  const prevScreen = globalThis.screen;
  const prevBroadcastChannel = globalThis.BroadcastChannel;
  const prevLocalStorage = globalThis.localStorage;
  const prevSessionStorage = globalThis.sessionStorage;
  const prevRaf = globalThis.requestAnimationFrame;
  const prevCancelRaf = globalThis.cancelAnimationFrame;

  let nextRvfcId = 1;
  const rvfcCallbacks = new Map();
  const cancelledRvfc = [];
  const rafQueue = [];

  const elements = new Map();
  const getEl = (id) => {
    if (!elements.has(id)) {
      const el = {
        id,
        hidden: id === 'connection',
        disabled: false,
        textContent: '',
        value: '',
        open: false,
        paused: false,
        srcObject: null,
        videoWidth: 1920,
        videoHeight: 1080,
        readyState: 4,
        style: {},
        classList: { add() {}, remove() {}, toggle() {} },
        addEventListener() {},
        removeEventListener() {},
        focus() {},
        play: () => Promise.resolve(),
        pause() { this.paused = true; },
      };
      if (id === 'screen') {
        el.requestVideoFrameCallback = (cb) => {
          const handle = nextRvfcId++;
          rvfcCallbacks.set(handle, cb);
          return handle;
        };
        el.cancelVideoFrameCallback = (handle) => {
          cancelledRvfc.push(handle);
          rvfcCallbacks.delete(handle);
        };
      }
      elements.set(id, el);
    }
    return elements.get(id);
  };

  let offerCalls = 0;
  let activePc = null;
  const sentRaw = [];
  let currentDecoded = 100;

  class FakeRTCPeerConnection {
    constructor() {
      this.connectionState = 'new';
      this.iceConnectionState = 'new';
      this.localDescription = { sdp: 'v=0\r\n' };
      activePc = this;
    }
    createDataChannel(name) {
      return {
        label: name,
        readyState: 'open',
        send: (msg) => { sentRaw.push(msg); },
        addEventListener() {},
      };
    }
    addTransceiver() { return {}; }
    async createOffer() { return { type: 'offer', sdp: 'v=0\r\n' }; }
    async setLocalDescription(desc) { this.localDescription = desc; }
    async setRemoteDescription() {}
    async getStats() {
      return new Map([['in-v', { type: 'inbound-rtp', kind: 'video', framesDecoded: currentDecoded, packetsReceived: 100 }]]);
    }
    close() { this.connectionState = 'closed'; }
  }

  globalThis.document = {
    documentElement: { lang: 'en' },
    visibilityState: 'visible',
    getElementById: getEl,
    addEventListener() {},
    removeEventListener() {},
  };
  globalThis.window = {
    RTCPeerConnection: FakeRTCPeerConnection,
    devicePixelRatio: 1,
    addEventListener() {},
    removeEventListener() {},
  };
  globalThis.localStorage = { getItem: () => null, setItem() {}, removeItem() {} };
  globalThis.sessionStorage = { getItem: () => null, setItem() {}, removeItem() {} };
  globalThis.RTCPeerConnection = FakeRTCPeerConnection;
  globalThis.MediaStream = class {
    addTrack() {}
    getVideoTracks() { return [{ kind: 'video' }]; }
  };
  globalThis.RTCRtpReceiver = { getCapabilities: () => ({ codecs: [] }) };
  globalThis.screen = { width: 1920, height: 1080 };
  globalThis.BroadcastChannel = undefined;
  globalThis.requestAnimationFrame = (cb) => {
    rafQueue.push(cb);
    return rafQueue.length;
  };
  globalThis.cancelAnimationFrame = () => {};
  globalThis.fetch = async (url) => {
    if (String(url).includes('/api/offer')) offerCalls++;
    return {
      ok: true,
      status: 200,
      text: async () => JSON.stringify({ sessionID: `sess-${offerCalls}`, sdp: 'v=0\r\n' }),
      json: async () => ({ sessionID: `sess-${offerCalls}`, sdp: 'v=0\r\n' }),
    };
  };

  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  try {
    const sessionMod = await import('../web/session.js');
    sessionMod.initSession({
      touchViewer: true,
      getHost: () => ({ name: 'TestHost', codecs: ['H264'] }),
      getDisplay: () => ({ id: 'disp-1', pixelWidth: 1920, pixelHeight: 1080 }),
      getPrefs: () => ({ fps: 60, audio: false, codec: 'H264', dataSaver: false }),
      refreshSound: () => {},
      scheduleHide: () => {},
      onFirstFrame: () => {},
      onDisplayChange: () => async () => {},
      getInput: () => ({ releaseAll() {} }),
      getTransfer: () => ({ resetSession() {}, showToast() {}, hasActionToast: () => false }),
      overlay: {
        hostUpdating: false,
        completedUpdateVersion: null,
        clearSlowConnect() {},
        startSlowConnectDiag() {},
        showConnection() {},
      },
    });

    await sessionMod.connect();
    assert.equal(offerCalls, 1);

    const video = getEl('screen');
    activePc.ontrack({ track: { kind: 'video' }, receiver: {} });
    activePc.connectionState = 'connected';
    activePc.onconnectionstatechange();
    assert.equal(rvfcCallbacks.size, 1);

    // Baseline tick
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(offerCalls, 1);

    // Stage 1 rebind + keyframe
    currentDecoded = 130;
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(video.srcObject, null);
    assert.ok(sentRaw.includes('request-keyframe'));
    assert.equal(offerCalls, 1);
    while (rafQueue.length) rafQueue.shift()();
    assert.ok(video.srcObject);

    // Stage 2 reconnect
    currentDecoded = 160;
    t.mock.timers.tick(3000);
    await flush();
    assert.equal(offerCalls, 2);
    assert.ok(cancelledRvfc.length > 0);

    sessionMod.stopSession();
    assert.equal(rvfcCallbacks.size, 0);
  } finally {
    t.mock.timers.reset();
    globalThis.document = prevDoc;
    globalThis.window = prevWin;
    globalThis.fetch = prevFetch;
    globalThis.MediaStream = prevMediaStream;
    globalThis.RTCPeerConnection = prevRtcPeerConnection;
    globalThis.RTCRtpReceiver = prevRtpReceiver;
    globalThis.screen = prevScreen;
    globalThis.BroadcastChannel = prevBroadcastChannel;
    globalThis.localStorage = prevLocalStorage;
    globalThis.sessionStorage = prevSessionStorage;
    globalThis.requestAnimationFrame = prevRaf;
    globalThis.cancelAnimationFrame = prevCancelRaf;
  }
});
