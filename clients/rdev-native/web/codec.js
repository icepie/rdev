// H.264 level limits, in macroblocks per frame and macroblocks per second.
const levels = [
  [0x1f, 3600, 108000], [0x20, 5120, 216000], [0x28, 8192, 245760],
  [0x2a, 8704, 522240], [0x32, 22080, 589824], [0x33, 36864, 983040],
  [0x34, 36864, 2073600],
];

// HEVC Main levels through 6.2 (8K@120), in luma samples.
const hevcLevels = [
  [30, 36864, 552960], [60, 122880, 3686400], [63, 245760, 7372800],
  [90, 552960, 16588800], [93, 983040, 33177600], [120, 2228224, 66846720],
  [123, 2228224, 133693440], [150, 8912896, 267386880], [153, 8912896, 534773760],
  [156, 8912896, 1069547520], [180, 35651584, 1069547520], [183, 35651584, 2139095040],
  [186, 35651584, 4278190080],
];

function fittedSize(width, height, fps, blockSize, frame, second, maxSide = Infinity) {
  const srcW = Math.max(2, Math.floor(width / 2) * 2);
  const srcH = Math.max(2, Math.floor(height / 2) * 2);
  const budget = Math.min(frame, Math.floor(second / fps));
  const fits = (w, h) =>
    Math.ceil(w / blockSize) * Math.ceil(h / blockSize) <= budget && Math.max(w, h) <= maxSide;
  if (fits(srcW, srcH)) return [srcW, srcH];
  let low = 0, high = 1;
  for (let i = 0; i < 40; i++) {
    const scale = (low + high) / 2;
    const w = Math.max(2, Math.floor((srcW * scale) / 2) * 2);
    const h = Math.max(2, Math.floor((srcH * scale) / 2) * 2);
    if (fits(w, h)) low = scale; else high = scale;
  }
  return [
    Math.max(2, Math.floor((srcW * low) / 2) * 2),
    Math.max(2, Math.floor((srcH * low) / 2) * 2),
  ];
}

const MC_CACHE_KEY = 'tr.mc.v1';

function readMediaCapCache() {
  try {
    const raw = localStorage.getItem(MC_CACHE_KEY);
    if (!raw) return { ua: navigator.userAgent, map: {} };
    const parsed = JSON.parse(raw);
    if (parsed && parsed.ua === navigator.userAgent && parsed.map && typeof parsed.map === 'object') {
      return parsed;
    }
  } catch {}
  return { ua: navigator.userAgent, map: {} };
}

async function cachedDecodingCheck(key, video, predicate) {
  const cache = readMediaCapCache();
  if (typeof cache.map[key] === 'boolean') return cache.map[key];
  const info = await navigator.mediaCapabilities.decodingInfo({ type: 'webrtc', video }).catch(() => null);
  if (!info) return false;
  const ok = Boolean(predicate(info));
  try {
    const fresh = readMediaCapCache();
    fresh.map[key] = ok;
    localStorage.setItem(MC_CACHE_KEY, JSON.stringify(fresh));
  } catch {}
  return ok;
}

function hasCompatibleHEVC(receiverCodecs, profileId = '1') {
  for (const { mimeType, sdpFmtpLine = '' } of receiverCodecs) {
    if (mimeType.toLowerCase() !== 'video/h265') continue;
    const fmtp = new Map(sdpFmtpLine.toLowerCase().split(';').map((field) => field.trim().split('=')));
    if ((fmtp.get('profile-id') ?? '1') === profileId &&
        (fmtp.get('tier-flag') ?? '0') === '0' &&
        (fmtp.get('tx-mode') ?? 'srst') === 'srst') {
      return true;
    }
  }
  return false;
}

export function hasMain10HEVC(receiverCodecs) {
  return hasCompatibleHEVC(receiverCodecs, '2');
}

export function sortVideoCodecs(localCodecs, preferred, autoHEVC, preferHdr = false) {
  const priority = (c) => {
    const name = String(c.mimeType).replace(/^video\//i, '').replaceAll('.', '').toUpperCase();
    if (name !== preferred) return (autoHEVC || preferHdr) && name === 'H264' ? 2 : 3;
    const fmtp = (c.sdpFmtpLine || '').toLowerCase();
    if (preferred === 'H265' && preferHdr) {
      return /(?:^|;)\s*profile-id=2(?:$|;)/.test(fmtp) ? 0 : 1;
    }
    return preferred === 'H264' && fmtp.includes('profile-level-id=6400') &&
      fmtp.includes('packetization-mode=1') ? 0 : 1;
  };
  return [...localCodecs].sort((a, b) => priority(a) - priority(b));
}

export function isIOSWebKit(nav = typeof navigator !== 'undefined' ? navigator : null) {
  if (!nav) return false;
  const ua = String(nav.userAgent || '');
  if (/\b(?:iPhone|iPad|iPod)\b/i.test(ua)) return true;
  return /\bMacintosh\b/i.test(ua) && Number(nav.maxTouchPoints || 0) > 1;
}

export async function probeHEVCLevel(display, fps, requirePowerEfficient = true, profileId = 1) {
  if (!navigator.mediaCapabilities?.decodingInfo) return null;
  const { pixelWidth: width, pixelHeight: height } = display;
  const pixels = width * height;
  const targetIdx = hevcLevels.findIndex(([, frame, second]) =>
    pixels <= frame && pixels * fps <= second && Math.max(width, height) <= Math.sqrt(frame * 8));
  const maxIdx = targetIdx === -1 ? hevcLevels.length - 1 : targetIdx;

  const base = profileId === 2 ? 'hevc10' : 'hevc';
  const runProbe = async (prefix, contentTypeFor, predicate) => {
    for (let i = maxIdx; i >= 0; i--) {
      const [level, frame, second] = hevcLevels[i];
      const [w, h] = fittedSize(width, height, fps, 1, frame, second, Math.sqrt(frame * 8));
      const video = {
        contentType: contentTypeFor(level),
        width: w,
        height: h,
        framerate: fps,
        bitrate: Math.min(50000000, Math.round(w * h * fps * 0.12)),
      };
      const ok = await cachedDecodingCheck(
        `${prefix}:${level}:${w}x${h}@${fps}`,
        video,
        predicate
      );
      if (ok) return level;
    }
    return null;
  };

  const fmtpType = (level) => `video/H265;profile-id=${profileId};tx-mode=SRST;level-id=${level}`;
  const level = await runProbe(
    requirePowerEfficient ? base : `${base}-s`,
    fmtpType,
    (info) => info.supported && info.smooth && (!requirePowerEfficient || info.powerEfficient)
  );
  if (level) return level;
  if (requirePowerEfficient) {
    return isIOSWebKit()
      ? runProbe(`${base}-pe`, fmtpType, (info) => info.supported && info.powerEfficient)
      : null;
  }

  const supportedLevel = await runProbe(`${base}-sup`, fmtpType, (info) => info.supported);
  if (supportedLevel || profileId !== 1) return supportedLevel;

  return runProbe(`${base}-bare`, () => 'video/H265', (info) => info.supported);
}

export async function supportsEfficientHEVC(hostCodecs, receiverCodecs, display, fps) {
  if (!hostCodecs.includes('H265') || !navigator.mediaCapabilities?.decodingInfo) return false;
  if (!hasCompatibleHEVC(receiverCodecs)) return false;

  const level = await probeHEVCLevel(display, fps, true);
  if (!level) return false;
  const entry = hevcLevels.find(([lvl]) => lvl === level);
  if (!entry) return false;
  const [, frame, second] = entry;
  const [w, h] = fittedSize(display.pixelWidth, display.pixelHeight, fps, 1, frame, second, Math.sqrt(frame * 8));
  const minAcceptablePixels = Math.min(display.pixelWidth * display.pixelHeight, 1280 * 720);
  return w * h >= minAcceptablePixels;
}

function applyH264LevelUpgrades(sdp, replacements) {
  if (!replacements.size) return sdp;
  return sdp.split('\r\n').map((line) =>
    line.startsWith('a=fmtp:') && line.includes('packetization-mode=1') ?
      line.replace(/profile-level-id=([0-9a-f]{6})\b/i,
        (original, id) => replacements.has(id) ? 'profile-level-id=' + replacements.get(id) : original) : line
  ).join('\r\n');
}

function applyHEVCLevelUpgrade(sdp, h265PTs, verifiedLevel, profileId = '1') {
  if (!verifiedLevel || !h265PTs.size) return sdp;
  const lines = sdp.split('\r\n');
  const out = [];
  for (let i = 0; i < lines.length; ) {
    if (!lines[i].startsWith('m=video ')) {
      out.push(lines[i++]);
      continue;
    }
    let end = i + 1;
    while (end < lines.length && !lines[end].startsWith('m=')) end++;
    const section = lines.slice(i, end);
    const sectionPTs = new Set();
    for (const line of section) {
      const m = /^a=rtpmap:(\d+)\s+(?:H265|HEVC)\/90000\b/i.exec(line);
      if (m && h265PTs.has(m[1])) sectionPTs.add(m[1]);
    }
    if (!sectionPTs.size) {
      out.push(...section);
      i = end;
      continue;
    }
    const seenFmtp = new Set();
    for (const line of section) {
      const match = /^a=fmtp:(\d+)\s+/.exec(line);
      if (match && sectionPTs.has(match[1])) seenFmtp.add(match[1]);
    }
    for (const line of section) {
      const match = /^a=fmtp:(\d+)\s+(.*)$/.exec(line);
      if (match && sectionPTs.has(match[1])) {
        const fmtp = new Map(match[2].toLowerCase().split(';').map((field) => field.trim().split('=')));
        if ((fmtp.get('profile-id') ?? '1') === profileId &&
            (fmtp.get('tier-flag') ?? '0') === '0' &&
            (fmtp.get('tx-mode') ?? 'srst') === 'srst') {
          const currentLevel = Number(fmtp.get('level-id') ?? 93);
          if (verifiedLevel > currentLevel) {
            out.push(/\blevel-id=\d+\b/i.test(line)
              ? line.replace(/\blevel-id=\d+\b/i, 'level-id=' + verifiedLevel)
              : `${line};level-id=${verifiedLevel}`);
            continue;
          }
        }
        out.push(line);
        continue;
      }
      out.push(line);
      if (profileId === '1' && verifiedLevel > 93) {
        const rtpmapMatch = /^a=rtpmap:(\d+)\s+(?:H265|HEVC)\/90000\b/i.exec(line);
        if (rtpmapMatch && sectionPTs.has(rtpmapMatch[1]) && !seenFmtp.has(rtpmapMatch[1])) {
          out.push(`a=fmtp:${rtpmapMatch[1]} level-id=${verifiedLevel};tx-mode=SRST`);
        }
      }
    }
    i = end;
  }
  return out.join('\r\n');
}

function applyOpusStereo(sdp) {
  const lines = sdp.split('\r\n');
  const out = [];
  for (let i = 0; i < lines.length; ) {
    if (!lines[i].startsWith('m=audio ')) {
      out.push(lines[i++]);
      continue;
    }
    let end = i + 1;
    while (end < lines.length && !lines[end].startsWith('m=')) end++;
    const section = lines.slice(i, end);
    const opusPTs = new Set();
    for (const line of section) {
      const m = /^a=rtpmap:(\d+)\s+opus\/48000\/2\b/i.exec(line);
      if (m) opusPTs.add(m[1]);
    }
    if (!opusPTs.size) {
      out.push(...section);
      i = end;
      continue;
    }
    const seenFmtp = new Set();
    for (const line of section) {
      const m = /^a=fmtp:(\d+)\s+(.*)$/.exec(line);
      if (m && opusPTs.has(m[1])) seenFmtp.add(m[1]);
    }
    for (const line of section) {
      const fmtpMatch = /^a=fmtp:(\d+)\s+(.*)$/.exec(line);
      if (fmtpMatch && opusPTs.has(fmtpMatch[1])) {
        const params = fmtpMatch[2].trim();
        if (!params) {
          out.push(`a=fmtp:${fmtpMatch[1]} stereo=1`);
        } else if (/(?:^|;)\s*stereo=/i.test(params)) {
          out.push(line);
        } else {
          out.push(params.endsWith(';')
            ? `a=fmtp:${fmtpMatch[1]} ${params}stereo=1`
            : `a=fmtp:${fmtpMatch[1]} ${params};stereo=1`);
        }
        continue;
      }
      out.push(line);
      const rtpmapMatch = /^a=rtpmap:(\d+)\s+opus\/48000\/2\b/i.exec(line);
      if (rtpmapMatch && !seenFmtp.has(rtpmapMatch[1])) {
        out.push(`a=fmtp:${rtpmapMatch[1]} stereo=1`);
      }
    }
    i = end;
  }
  return out.join('\r\n');
}

async function applyOfferCandidates(pc, offer, candidates) {
  const tried = new Set();
  for (const sdp of candidates) {
    if (tried.has(sdp)) continue;
    tried.add(sdp);
    try {
      await pc.setLocalDescription(sdp === offer.sdp ? offer : { type: offer.type, sdp });
      return;
    } catch (error) {
      if (error?.name !== 'InvalidModificationError' || sdp === offer.sdp) throw error;
    }
  }
}

function waitForIceGatheringComplete(pc, timeoutMs = 5000) {
  if (pc.iceGatheringState === 'complete') return Promise.resolve();
  return new Promise((resolve) => {
    const finish = () => {
      clearTimeout(timer);
      pc.removeEventListener('icegatheringstatechange', onStateChange);
      resolve();
    };
    const onStateChange = () => {
      if (pc.iceGatheringState === 'complete') finish();
    };
    const timer = setTimeout(finish, timeoutMs);
    pc.addEventListener('icegatheringstatechange', onStateChange);
    onStateChange();
  });
}

export async function setAudioOffer(pc) {
  const offer = await pc.createOffer();
  await applyOfferCandidates(pc, offer, [applyOpusStereo(offer.sdp), offer.sdp]);
}

export async function setViewerOffer(pc, display, fps, codec, preferHdr = false) {
  const offer = await pc.createOffer();
  const normalizedCodec = String(codec || 'auto').toUpperCase();
  const wantH264 = normalizedCodec === 'AUTO' || normalizedCodec === 'H264';
  const wantH265 = normalizedCodec === 'AUTO' || normalizedCodec === 'H265' || normalizedCodec === 'HEVC';
  if ((!wantH264 && !wantH265) || !navigator.mediaCapabilities?.decodingInfo) {
    await applyOfferCandidates(pc, offer, [applyOpusStereo(offer.sdp), offer.sdp]);
    await waitForIceGatheringComplete(pc);
    return { hevcLevel: null };
  }

  const { pixelWidth: width, pixelHeight: height } = display;
  const replacements = new Map();
  let h264Work = Promise.resolve();
  if (wantH264) {
    const blocks = Math.ceil(width / 16) * Math.ceil(height / 16);
    const targetIdx = levels.findIndex(([, frame, second]) => blocks <= frame && blocks * fps <= second);
    const maxIdx = targetIdx === -1 ? levels.length - 1 : targetIdx;
    const targetLevel = levels[maxIdx][0];

    const profileIDs = new Set([...offer.sdp.matchAll(/profile-level-id=((?:42e0|4d00|4d40|640c|6400)[0-9a-f]{2})\b/gi)]
      .map((m) => m[1]));
    h264Work = Promise.all([...profileIDs].map(async (id) => {
      const currentLevel = parseInt(id.slice(-2), 16);
      if (currentLevel >= targetLevel) return;
      for (let i = maxIdx; i >= 0; i--) {
        const [lvl, frame, second] = levels[i];
        if (lvl <= currentLevel) break;
        const higher = id.slice(0, 4) + lvl.toString(16).padStart(2, '0');
        const [w, h] = fittedSize(width, height, fps, 16, frame, second);
        const video = { contentType: 'video/H264;packetization-mode=1;profile-level-id=' + higher,
          width: w, height: h, framerate: fps, bitrate: Math.min(50000000, Math.round(w * h * fps * 0.12)) };
        const ok = await cachedDecodingCheck(`h264:${higher}:${w}x${h}@${fps}`, video,
          (info) => info.supported && info.smooth);
        if (ok) {
          replacements.set(id, higher);
          break;
        }
      }
    }));
  }

  const h265PTs = new Set(
    wantH265
      ? [...offer.sdp.matchAll(/^a=rtpmap:(\d+)\s+(?:H265|HEVC)\/90000\b/gim)].map((m) => m[1])
      : []
  );
  const hevcMainWork = h265PTs.size
    ? probeHEVCLevel(display, fps, normalizedCodec === 'AUTO', 1)
    : Promise.resolve(null);
  const hevcMain10Work = h265PTs.size && preferHdr
    ? probeHEVCLevel(display, fps, false, 2)
    : Promise.resolve(null);

  const [, verifiedMainLevel, verifiedMain10Level] = await Promise.all([h264Work, hevcMainWork, hevcMain10Work]);

  const sdpWithH264 = applyH264LevelUpgrades(offer.sdp, replacements);
  let sdpWithVideo = applyHEVCLevelUpgrade(sdpWithH264, h265PTs, verifiedMainLevel, '1');
  if (preferHdr) sdpWithVideo = applyHEVCLevelUpgrade(sdpWithVideo, h265PTs, verifiedMain10Level, '2');
  const sdpWithAll = applyOpusStereo(sdpWithVideo);

  await applyOfferCandidates(pc, offer, [
    sdpWithAll,
    applyOpusStereo(sdpWithH264),
    sdpWithVideo,
    sdpWithH264,
    applyOpusStereo(offer.sdp),
    offer.sdp,
  ]);
  await waitForIceGatheringComplete(pc);
  return { hevcLevel: preferHdr ? (verifiedMain10Level ?? verifiedMainLevel) : verifiedMainLevel };
}

export function createJitterBufferController(pc, isActive) {
  let videoReceiver = null;
  let targetMs = null;
  let timer = null;
  const apply = (ms) => {
    if (!videoReceiver || targetMs === ms) return;
    targetMs = ms;
    if ('playoutDelayHint' in videoReceiver) videoReceiver.playoutDelayHint = ms === null ? null : ms / 1000;
    if ('jitterBufferTarget' in videoReceiver) videoReceiver.jitterBufferTarget = ms;
  };
  const stop = () => {
    if (timer) {
      clearTimeout(timer);
      timer = null;
    }
  };
  const probe = async () => {
    if (!isActive() || !videoReceiver || pc.connectionState !== 'connected') return;
    try {
      const report = await pc.getStats();
      if (!isActive()) return;
      let pair = null;
      for (const r of report.values()) {
        if (r.type === 'candidate-pair' && (r.selected || (r.nominated && r.state === 'succeeded'))) {
          pair = r;
          break;
        }
      }
      const rttMs = Number.isFinite(pair?.currentRoundTripTime) ? pair.currentRoundTripTime * 1000 : null;
      if (rttMs !== null) {
        if (rttMs >= 80) apply(50);
        else if (rttMs >= 20) apply(30);
        else if (rttMs < 3) apply(0);
        else if (rttMs < 15) apply(null);
      }
    } catch {}
  };
  const schedule = (delayMs, step = 0) => {
    stop();
    if (!isActive() || pc.connectionState !== 'connected') return;
    timer = setTimeout(async () => {
      timer = null;
      await probe();
      schedule(step === 0 ? 400 : (step === 1 ? 900 : 5000), step + 1);
    }, delayMs);
  };
  return {
    setReceiver(receiver) { videoReceiver = receiver || null; },
    start() { schedule(200, 0); },
    stop,
  };
}

export function codecName(name) {
  return String(name)
    .replace(/^video\//i, '')
    .replaceAll('.', '')
    .toUpperCase();
}

export function isHevcDecodeFailure({
  diagBefore,
  diagAfter,
  keyframeRequested,
  codecPref,
  hostSupportsH264,
  alreadyFellBack,
  streamReady,
} = {}) {
  if (!diagBefore || !diagAfter) return false;
  return (
    codecPref === 'auto' &&
    !alreadyFellBack &&
    hostSupportsH264 === true &&
    keyframeRequested === true &&
    /h265|hevc/i.test(diagAfter.codec || '') &&
    !streamReady &&
    diagAfter.framesDecoded === 0 &&
    Math.max(diagBefore.packetsLost || 0, diagAfter.packetsLost || 0) === 0 &&
    (diagAfter.framesReceived || 0) >= 2 &&
    (diagAfter.packetsReceived || 0) >= 30 &&
    (diagAfter.framesReceived || 0) - (diagBefore.framesReceived || 0) >= 2 &&
    (diagAfter.packetsReceived || 0) - (diagBefore.packetsReceived || 0) >= 15
  );
}

export function createHevcFallbackTracker() {
  let zeroDecodeSessions = 0;
  return {
    reset() {
      zeroDecodeSessions = 0;
    },
    get count() {
      return zeroDecodeSessions;
    },
    record(args) {
      zeroDecodeSessions = isHevcDecodeFailure(args) ? zeroDecodeSessions + 1 : 0;
      return zeroDecodeSessions >= 2;
    },
  };
}
