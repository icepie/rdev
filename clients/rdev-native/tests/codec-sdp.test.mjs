import test from 'node:test';
import assert from 'node:assert/strict';
import { probeHEVCLevel, setAudioOffer, setViewerOffer } from '../web/codec.js';

function makePc(offerSdp, failPredicate = null) {
  const calls = [];
  return {
    calls,
    iceGatheringState: 'complete',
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

const MAIN_AND_BASELINE_SDP = [
  'v=0',
  'o=- 1 2 IN IP4 127.0.0.1',
  's=-',
  't=0 0',
  'm=video 9 UDP/TLS/RTP/SAVPF 102 103 104 105 106',
  'a=rtpmap:102 H264/90000',
  'a=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d001f',
  'a=rtpmap:103 H264/90000',
  'a=fmtp:103 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d401f',
  'a=rtpmap:104 H264/90000',
  'a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f',
  'a=rtpmap:105 H264/90000',
  'a=fmtp:105 level-asymmetry-allowed=1;packetization-mode=0;profile-level-id=4d001f',
  'a=rtpmap:106 H264/90000',
  'a=fmtp:106 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d001f',
  '',
].join('\r\n');

function withMockMediaCapabilities(decodingInfo, fn, opts = {}) {
  const prevNav = Object.getOwnPropertyDescriptor(globalThis, 'navigator');
  const prevStorage = Object.getOwnPropertyDescriptor(globalThis, 'localStorage');
  const store = new Map();
  const userAgent = opts.userAgent ?? 'linux-chrome-test';
  if (opts.initialCache) {
    store.set('tr.mc.v1', JSON.stringify({ ua: userAgent, map: opts.initialCache }));
  }
  Object.defineProperty(globalThis, 'localStorage', {
    configurable: true,
    value: {
      getItem: (k) => (store.has(k) ? store.get(k) : null),
      setItem: (k, v) => { store.set(k, String(v)); },
      removeItem: (k) => { store.delete(k); },
    },
  });
  Object.defineProperty(globalThis, 'navigator', {
    configurable: true,
    value: {
      userAgent,
      maxTouchPoints: opts.maxTouchPoints ?? 0,
      mediaCapabilities: { decodingInfo },
    },
  });
  return Promise.resolve().then(fn).finally(() => {
    if (prevNav) Object.defineProperty(globalThis, 'navigator', prevNav);
    else delete globalThis.navigator;
    if (prevStorage) Object.defineProperty(globalThis, 'localStorage', prevStorage);
    else delete globalThis.localStorage;
  });
}

test('setViewerOffer upgrades H.264 Main (4d00/4d40) at 30/60/120 fps and preserves packetization-mode=0', async () => {
  const expectedByFps = [
    [30, '32'],
    [60, '33'],
    [120, '34'],
  ];
  for (const [fps, lvl] of expectedByFps) {
    const probed = [];
    await withMockMediaCapabilities(async (cfg) => {
      probed.push(cfg.video.contentType);
      return { supported: true, smooth: true, powerEfficient: true };
    }, async () => {
      const pc = makePc(MAIN_AND_BASELINE_SDP);
      await setViewerOffer(pc, { pixelWidth: 2560, pixelHeight: 1440 }, fps, 'h264');
      const sdp = pc.calls.at(-1);
      assert.match(sdp, new RegExp(`a=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d00${lvl}\\r\\n`));
      assert.match(sdp, new RegExp(`a=fmtp:103 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d40${lvl}\\r\\n`));
      assert.match(sdp, new RegExp(`a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e0${lvl}\\r\\n`));
      assert.match(sdp, /a=fmtp:105 level-asymmetry-allowed=1;packetization-mode=0;profile-level-id=4d001f\r\n/);
      assert.match(sdp, new RegExp(`a=fmtp:106 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d00${lvl}\\r\\n`));
      // Duplicate 4d001f fmtp lines must only trigger one decoder probe per profile-level-id.
      assert.equal(probed.filter((c) => c.includes('4d00')).length, 1);
    });
  }
});

test('setViewerOffer leaves Main at 3.1 when rejected and steps down to highest supported level', async () => {
  await withMockMediaCapabilities(async (cfg) => {
    if (cfg.video.contentType.includes('profile-level-id=4d')) {
      return { supported: false, smooth: false, powerEfficient: false };
    }
    return { supported: true, smooth: true, powerEfficient: true };
  }, async () => {
    const pc = makePc(MAIN_AND_BASELINE_SDP);
    await setViewerOffer(pc, { pixelWidth: 2560, pixelHeight: 1440 }, 60, 'h264');
    const sdp = pc.calls.at(-1);
    assert.match(sdp, /a=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d001f\r\n/);
    assert.match(sdp, /a=fmtp:103 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d401f\r\n/);
    assert.match(sdp, /a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e033\r\n/);
  });

  await withMockMediaCapabilities(async (cfg) => {
    const m = cfg.video.contentType.match(/profile-level-id=4d(?:00|40)([0-9a-f]{2})/i);
    if (m && parseInt(m[1], 16) > 0x2a) {
      return { supported: true, smooth: false, powerEfficient: false };
    }
    return { supported: true, smooth: true, powerEfficient: true };
  }, async () => {
    const pc = makePc(MAIN_AND_BASELINE_SDP);
    await setViewerOffer(pc, { pixelWidth: 2560, pixelHeight: 1440 }, 60, 'h264');
    const sdp = pc.calls.at(-1);
    assert.match(sdp, /a=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d002a\r\n/);
    assert.match(sdp, /a=fmtp:103 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d402a\r\n/);
  });
});

const SAFARI_HEVC_SDP = [
  'v=0',
  'o=- 1 2 IN IP4 127.0.0.1',
  's=-',
  't=0 0',
  'm=video 9 UDP/TLS/RTP/SAVPF 96 35',
  'a=rtpmap:96 H264/90000',
  'a=fmtp:96 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640c1f',
  'a=rtpmap:35 H265/90000',
  '',
].join('\r\n');

test('setViewerOffer inserts H265 fmtp when offer omits it and falls back to supported-only on explicit H265', async () => {
  await withMockMediaCapabilities(async (cfg) => {
    if (cfg.video.contentType.startsWith('video/H265')) {
      return { supported: true, smooth: false, powerEfficient: false };
    }
    return { supported: true, smooth: true, powerEfficient: false };
  }, async () => {
    const pc = makePc(SAFARI_HEVC_SDP);
    const meta = await setViewerOffer(pc, { pixelWidth: 2560, pixelHeight: 1440 }, 60, 'H265');
    assert.equal(meta.hevcLevel, 150);
    const sdp = pc.calls.at(-1);
    assert.match(sdp, /a=rtpmap:35 H265\/90000\r\na=fmtp:35 level-id=150;tx-mode=SRST\r\n/);
    assert.equal(await probeHEVCLevel({ pixelWidth: 2560, pixelHeight: 1440 }, 60, true, 1), null);
  });
});

test('probeHEVCLevel keeps highest smooth level instead of jumping to unsmooth higher level', async () => {
  await withMockMediaCapabilities(async (cfg) => {
    const m = cfg.video.contentType.match(/level-id=(\d+)/i);
    const lvl = m ? Number(m[1]) : 0;
    return { supported: true, smooth: lvl <= 123, powerEfficient: lvl <= 123 };
  }, async () => {
    const level = await probeHEVCLevel({ pixelWidth: 2560, pixelHeight: 1440 }, 60, false, 1);
    assert.equal(level, 123);
  });
});

test('probeHEVCLevel falls back to bare video/H265 when fmtp params are rejected on explicit H265', async () => {
  await withMockMediaCapabilities(async (cfg) => {
    if (cfg.video.contentType === 'video/H265') {
      return { supported: true, smooth: false, powerEfficient: false };
    }
    return { supported: false, smooth: false, powerEfficient: false };
  }, async () => {
    const pc = makePc(SAFARI_HEVC_SDP);
    const meta = await setViewerOffer(pc, { pixelWidth: 2560, pixelHeight: 1440 }, 60, 'H265');
    assert.equal(meta.hevcLevel, 150);
    assert.match(pc.calls.at(-1), /a=fmtp:35 level-id=150;tx-mode=SRST\r\n/);
  });

  await withMockMediaCapabilities(async () => (
    { supported: false, smooth: false, powerEfficient: false }
  ), async () => {
    const pc = makePc(SAFARI_HEVC_SDP);
    const meta = await setViewerOffer(pc, { pixelWidth: 2560, pixelHeight: 1440 }, 60, 'H265');
    assert.equal(meta.hevcLevel, null);
    assert.doesNotMatch(pc.calls.at(-1), /a=fmtp:35/);
  });
});

test('setViewerOffer scopes H265 fmtp insertion to m=video when m=audio reuses the same payload type', async () => {
  const sdpWithAudioReuse = [
    'v=0',
    'o=- 1 2 IN IP4 127.0.0.1',
    's=-',
    't=0 0',
    'm=audio 9 UDP/TLS/RTP/SAVPF 35',
    'a=rtpmap:35 opus/48000/2',
    'a=fmtp:35 minptime=10;useinbandfec=1',
    'm=video 9 UDP/TLS/RTP/SAVPF 35',
    'a=rtpmap:35 H265/90000',
    '',
  ].join('\r\n');
  await withMockMediaCapabilities(async () => (
    { supported: true, smooth: false, powerEfficient: false }
  ), async () => {
    const pc = makePc(sdpWithAudioReuse);
    const meta = await setViewerOffer(pc, { pixelWidth: 2560, pixelHeight: 1440 }, 60, 'H265');
    assert.equal(meta.hevcLevel, 150);
    const out = pc.calls.at(-1);
    assert.match(out, /a=rtpmap:35 opus\/48000\/2\r\na=fmtp:35 minptime=10;useinbandfec=1;stereo=1\r\n/);
    assert.match(out, /a=rtpmap:35 H265\/90000\r\na=fmtp:35 level-id=150;tx-mode=SRST\r\n/);
  });
});
