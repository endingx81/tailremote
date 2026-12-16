import test from 'node:test';
import assert from 'node:assert/strict';
import { setAudioOffer, setViewerOffer } from '../web/codec.js';

function makePc(offerSdp, failPredicate = null) {
  const calls = [];
  return {
    calls,
    async createOffer() {
      return { type: 'offer', sdp: offerSdp };
    },
    async setLocalDescription(desc) {
      calls.push(desc.sdp);
      if (failPredicate && failPredicate(desc.sdp, calls.length)) {
        const err = new Error('SDP modification rejected');
        err.name = 'InvalidModificationError';
        throw err;
      }
    },
  };
}

const SAMPLE_SDP = [
  'v=0',
  'o=- 1 2 IN IP4 127.0.0.1',
  's=-',
  't=0 0',
  'm=video 9 UDP/TLS/RTP/SAVPF 104',
  'a=rtpmap:104 H264/90000',
  'a=fmtp:104 packetization-mode=1;profile-level-id=42e01f',
  'm=audio 9 UDP/TLS/RTP/SAVPF 111',
  'a=recvonly',
  'a=rtpmap:111 opus/48000/2',
  'a=fmtp:111 minptime=10;useinbandfec=1',
  '',
].join('\r\n');

test('setViewerOffer adds stereo=1 to Opus fmtp even without mediaCapabilities', async () => {
  const pc = makePc(SAMPLE_SDP);
  await setViewerOffer(pc, { pixelWidth: 1920, pixelHeight: 1080 }, 60, 'auto');
  assert.equal(pc.calls.length, 1);
  assert.match(pc.calls[0], /a=fmtp:111 minptime=10;useinbandfec=1;stereo=1\r\n/);
  assert.match(pc.calls[0], /a=fmtp:104 packetization-mode=1;profile-level-id=42e01f\r\n/);
});

test('setAudioOffer adds stereo=1 without duplicating existing stereo parameter', async () => {
  const alreadyStereo = SAMPLE_SDP.replace(
    'a=fmtp:111 minptime=10;useinbandfec=1',
    'a=fmtp:111 minptime=10;stereo=1;useinbandfec=1'
  );
  const pc = makePc(alreadyStereo);
  await setAudioOffer(pc);
  assert.equal(pc.calls.length, 1);
  assert.equal(pc.calls[0], alreadyStereo);
});

test('setAudioOffer preserves explicit stereo=0', async () => {
  const monoOffer = SAMPLE_SDP.replace(
    'a=fmtp:111 minptime=10;useinbandfec=1',
    'a=fmtp:111 minptime=10;stereo=0'
  );
  const pc = makePc(monoOffer);
  await setAudioOffer(pc);
  assert.equal(pc.calls.length, 1);
  assert.equal(pc.calls[0], monoOffer);
});

test('setAudioOffer inserts a=fmtp line when Opus has no fmtp', async () => {
  const noFmtp = SAMPLE_SDP.replace('a=fmtp:111 minptime=10;useinbandfec=1\r\n', '');
  const pc = makePc(noFmtp);
  await setAudioOffer(pc);
  assert.equal(pc.calls.length, 1);
  assert.match(pc.calls[0], /a=rtpmap:111 opus\/48000\/2\r\na=fmtp:111 stereo=1\r\n/);
});

test('setAudioOffer falls back to unmodified offer on InvalidModificationError', async () => {
  const pc = makePc(SAMPLE_SDP, (sdp) => sdp.includes('stereo=1'));
  await setAudioOffer(pc);
  assert.equal(pc.calls.length, 2);
  assert.match(pc.calls[0], /stereo=1/);
  assert.equal(pc.calls[1], SAMPLE_SDP);
});

test('setViewerOffer preserves video level upgrades when stereo=1 is rejected', async () => {
  const prevNav = Object.getOwnPropertyDescriptor(globalThis, 'navigator');
  Object.defineProperty(globalThis, 'navigator', {
    configurable: true,
    value: {
      userAgent: 'test-ua',
      mediaCapabilities: {
        async decodingInfo() {
          return { supported: true, smooth: true, powerEfficient: true };
        },
      },
    },
  });
  try {
    const pc = makePc(SAMPLE_SDP, (sdp) => sdp.includes('stereo=1'));
    await setViewerOffer(pc, { pixelWidth: 3840, pixelHeight: 2160 }, 60, 'h264');
    const accepted = pc.calls.at(-1);
    assert.doesNotMatch(accepted, /stereo=1/);
    assert.match(accepted, /profile-level-id=42e034\r\n/);
  } finally {
    if (prevNav) Object.defineProperty(globalThis, 'navigator', prevNav);
    else delete globalThis.navigator;
  }
});
