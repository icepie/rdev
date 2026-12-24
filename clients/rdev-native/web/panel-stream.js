import { api } from './api.js';
import { copyTextToClipboard } from './clipboard-data.js';
import { t } from './i18n.js';
import { canSwapCtrlCmd } from './input.js';

export function formatNetworkPath(path) {
  if (!path) return '';
  if (path === 'direct') return 'Direct';
  if (path.startsWith('relay:')) {
    const region = path.slice(6).trim();
    return region ? 'DERP (' + region + ')' : 'DERP';
  }
  return '';
}

export function el(tag, text, css) {
  const n = document.createElement(tag);
  if (text) n.textContent = text;
  if (css) n.className = css;
  return n;
}

export function segmentedField(parent, label, choices, selected, onChange) {
  const row = el('div', null, 'field');
  const group = el('div', null, 'segmented');
  group.setAttribute('role', 'group');
  group.setAttribute('aria-label', label);
  const buttons = [];
  for (const [value, title] of choices) {
    const button = el('button', title);
    button.type = 'button';
    button.setAttribute('aria-pressed', String(value === selected));
    button.onclick = () => {
      for (const item of buttons) item.setAttribute('aria-pressed', String(item === button));
      onChange(value);
    };
    buttons.push(button);
    group.append(button);
  }
  row.append(el('span', label), group);
  parent.append(row);
  return row;
}

function selectField(parent, label, choices, selected, onChange) {
  const row = el('label', null, 'field');
  const select = el('select');
  for (const [value, title] of choices) select.add(new Option(title, value));
  select.value = selected;
  select.onchange = () => onChange(select.value);
  row.append(el('span', label), select);
  parent.append(row);
  return row;
}

export function renderStreamPanel({
  panel,
  content,
  touchViewer,
  input,
  getHost,
  getDisplay,
  getPrefs,
  getSwapCtrlCmd,
  setSwapCtrlCmd,
  getCurrent,
  save,
  codecName,
  preference,
  setDataSaver,
  refreshHud,
  subscribeRtcStats,
  getLatestRtcStats,
  closePanel,
  showToast,
}) {
  const prefs = getPrefs();
  const modeRow = segmentedField(
    content,
    t('panel.streamMode'),
    [
      ['auto', t('panel.auto')],
      ['saver', t('panel.dataSaver')],
    ],
    prefs.dataSaver ? 'saver' : 'auto',
    (value) => setDataSaver(value === 'saver'),
  );
  const modeButtons = [...modeRow.querySelectorAll('.segmented button')];
  const syncDataSaverUi = (isSaver) => {
    if (modeButtons[0]) modeButtons[0].setAttribute('aria-pressed', String(!isSaver));
    if (modeButtons[1]) modeButtons[1].setAttribute('aria-pressed', String(Boolean(isSaver)));
  };
  content.append(el('p', t('panel.streamModeDesc'), 'sub'));
  segmentedField(
    content,
    t('panel.statsHud'),
    [
      ['off', t('panel.off')],
      ['on', t('panel.on')],
    ],
    prefs.hud ? 'on' : 'off',
    (v) => {
      const currentPrefs = getPrefs();
      if (!currentPrefs) return;
      currentPrefs.hud = v === 'on';
      save();
      refreshHud();
    },
  );
  if (getHost()?.platform === 'windows') {
    const cadBtn = el('button', t('panel.sendCad'), 'panelActionBtn');
    cadBtn.type = 'button';
    cadBtn.onclick = () => {
      input?.sendSas?.();
      closePanel();
    };
    content.append(cadBtn);
  }
  const details = el('details');
  const summary = el('summary', t('panel.advanced'));
  details.append(summary);
  const browserCodecs = window.RTCRtpReceiver?.getCapabilities?.('video')?.codecs;
  const supported = (getHost().codecs || []).filter(
    (c) => !browserCodecs || browserCodecs.some((b) => codecName(b.mimeType) === codecName(c)),
  );
  const codecRow = selectField(
    details,
    t('panel.codec'),
    [['auto', t('panel.automatic')], ...supported.map((c) => [c, c])],
    prefs.codec,
    (v) => preference('codec', v),
  );
  const codecSelect = codecRow.querySelector('select');
  if (getDisplay()?.hdr === true) {
    segmentedField(details, t('panel.hdr'), [['off', t('panel.off')], ['on', t('panel.on')]],
      prefs.hdr ? 'on' : 'off', (v) => preference('hdr', v === 'on'));
  }
  if (canSwapCtrlCmd(getHost()?.platform, touchViewer)) {
    segmentedField(details, t('panel.swapCtrlCmd'), [['off', t('panel.off')], ['on', t('panel.on')]],
      getSwapCtrlCmd?.() ? 'on' : 'off', (v) => setSwapCtrlCmd?.(v === 'on'));
  }
  const readings = el('dl', null, 'readings');
  function reading(label) {
    const value = el('dd', 'Waiting for media…');
    readings.append(el('dt', label), value);
    return value;
  }
  const sender = reading('Host Encoder');
  const receiver = reading('Browser Decoder');
  const network = reading('Connection');
  const relayFixRow = el('dd', null, 'relay-fix-row');
  relayFixRow.hidden = true;
  const relayFixBtn = el('button', t('panel.relayFixAction'), 'relay-fix-btn');
  relayFixBtn.type = 'button';
  let relayCopyTimer = null;
  let stopStats = null;
  let previousSession, previousSender, previousReceiver, samplingSender;
  let lastNetworkPath = '';
  let lastRttText = '';
  let lastMbpsText = '';

  relayFixBtn.onclick = async () => {
    const path = formatNetworkPath(lastNetworkPath) || 'DERP';
    const detail = lastRttText ? ' (' + lastRttText + ')' : '';
    const host = getHost().name || 'this host';
    const prompt = t('panel.relayFixPrompt', { path, detail, host });
    await copyTextToClipboard(prompt);
    relayFixBtn.textContent = t('panel.relayFixCopied');
    clearTimeout(relayCopyTimer);
    relayCopyTimer = setTimeout(() => {
      relayCopyTimer = null;
      relayFixBtn.textContent = t('panel.relayFixAction');
    }, 1800);
  };
  relayFixRow.append(relayFixBtn);
  readings.append(relayFixRow);
  details.append(readings);
  content.append(details);

  const wakeablePeers = getHost()?.wakeablePeers;
  if (Array.isArray(wakeablePeers) && wakeablePeers.length > 0) {
    const wolSection = el('div', null, 'wolSection');
    wolSection.append(el('div', t('wol.section'), 'wolTitle'));
    const wolList = el('div', null, 'wolList');
    const formatLastSeen = (raw) => {
      if (!raw || typeof raw !== 'string') return '';
      const ts = Date.parse(raw);
      if (!Number.isFinite(ts) || new Date(ts).getUTCFullYear() < 2000) return '';
      const elapsed = Math.max(0, Math.floor((Date.now() - ts) / 1000));
      if (elapsed < 60) return t('time.justNow');
      if (elapsed < 3600) return t('time.minAgo', { n: Math.floor(elapsed / 60) });
      if (elapsed < 86400) return t('time.hourAgo', { n: Math.floor(elapsed / 3600) });
      return t('time.dayAgo', { n: Math.floor(elapsed / 86400) });
    };
    for (const peer of wakeablePeers) {
      if (!peer?.mac) continue;
      const row = el('div', null, 'wolRow');
      const info = el('div', null, 'wolInfo');
      const rel = formatLastSeen(peer.lastSeen);
      const meta = rel ? `${t('wol.offline')} · ${rel}` : t('wol.offline');
      info.append(el('span', peer.name || peer.mac, 'wolName'), el('span', meta, 'wolMeta'));
      const btn = el('button', t('wol.wake'), 'wolBtn');
      btn.type = 'button';
      btn.onclick = async () => {
        btn.disabled = true;
        try {
          const payload = { mac: peer.mac };
          if (peer.broadcast) payload.broadcast = peer.broadcast;
          const res = await api('/api/wake', 'POST', payload);
          const via = res?.via || getHost()?.name || '';
          if (showToast) showToast(t('wol.sentVia', { host: via }), 4000);
        } catch (error) {
          if (showToast) showToast(error?.message || t('wol.failed'), 5000);
        } finally {
          btn.disabled = false;
        }
      };
      row.append(info, btn);
      wolList.append(row);
    }
    if (wolList.childElementCount > 0) {
      wolSection.append(wolList);
      content.append(wolSection);
    }
  }

  const join = (...values) => values.filter(Boolean).join(' · ');
  const renderNetwork = () => {
    network.textContent = join(formatNetworkPath(lastNetworkPath), lastRttText, lastMbpsText) || 'Waiting for network…';
    relayFixRow.hidden = !lastNetworkPath.startsWith('relay:');
  };
  const isVisible = (session) =>
    document.visibilityState === 'visible' &&
    session === getCurrent() &&
    panel.open &&
    details.open &&
    details.isConnected;

  function mediaReadout(record, implementation, efficient, timeKey, frameKey, previous) {
    const count = record[frameKey] - (previous?.[frameKey] ?? 0);
    const seconds = record[timeKey] - (previous?.[timeKey] ?? 0);
    return join(
      record[implementation],
      record[efficient] === true && 'HW',
      record.frameWidth && record.frameHeight && record.frameWidth + ' × ' + record.frameHeight,
      Number.isFinite(record.framesPerSecond) && Math.round(record.framesPerSecond) + ' fps',
      count > 0 && seconds >= 0 && `${((seconds * 1000) / count).toFixed(1)} ms/f`,
    );
  }
  async function readSender(session) {
    if (samplingSender || !session?.id || !isVisible(session)) return;
    samplingSender = true;
    try {
      const record = await api('/api/sessions/' + encodeURIComponent(session.id) + '/stats');
      if (!isVisible(session)) return;
      sender.textContent =
        mediaReadout(
          record,
          'encoderImplementation',
          'powerEfficientEncoder',
          'totalEncodeTime',
          'framesEncoded',
          previousSender,
        ) || 'Waiting for encoder…';
      lastNetworkPath = record.networkPath || '';
      renderNetwork();
      previousSender = record;
    } catch (error) {
      if (isVisible(session)) sender.textContent = error?.message || String(error);
    } finally {
      samplingSender = false;
    }
  }
  function applyReceiverReport(session, report) {
    if (session !== getCurrent() || !panel.open || !details.isConnected || !report) return;
    const inbound = [...report.values()].find(
      (r) => r.type === 'inbound-rtp' && r.kind === 'video',
    );
    if (!inbound) return;
    const codec = report.get(inbound.codecId)?.mimeType?.split('/')[1];
    if (codec && getPrefs()?.codec === 'auto')
      codecSelect.options[0].text = t('panel.automaticCodec', { codec });
    if (!details.open) return;
    const pair = report.get(report.get(inbound.transportId)?.selectedCandidatePairId);
    const dt = previousReceiver ? (inbound.timestamp - previousReceiver.timestamp) / 1000 : 0;
    const bits = (inbound.bytesReceived - previousReceiver?.bytesReceived) * 8;
    receiver.textContent = join(
      codec,
      mediaReadout(
        inbound,
        'decoderImplementation',
        'powerEfficientDecoder',
        'totalDecodeTime',
        'framesDecoded',
        previousReceiver,
      ),
      Number.isFinite(inbound.framesDropped) && `dropped ${inbound.framesDropped}`,
    );
    lastRttText = Number.isFinite(pair?.currentRoundTripTime)
      ? `${Math.round(pair.currentRoundTripTime * 1000)} ms RTT`
      : '';
    lastMbpsText = dt > 0 && bits >= 0 ? (bits / 1e6 / dt).toFixed(1) + ' Mbps' : '';
    renderNetwork();
    previousReceiver = inbound;
  }
  const resetSessionStats = (session) => {
    if (session === previousSession) return;
    previousSession = session;
    previousReceiver = previousSender = null;
    lastNetworkPath = lastRttText = lastMbpsText = '';
  };
  const onStatsTick = (session, report, error) => {
    if (!session?.id || !isVisible(session)) return;
    resetSessionStats(session);
    if (error) receiver.textContent = error?.message || String(error);
    else if (report) applyReceiverReport(session, report);
    void readSender(session);
  };
  details.ontoggle = () => {
    stopStats?.();
    stopStats = null;
    if (!details.open) return;
    const session = getCurrent();
    if (session?.id && isVisible(session)) {
      resetSessionStats(session);
      const cached = getLatestRtcStats?.(session);
      if (cached) applyReceiverReport(session, cached);
      void readSender(session);
    }
    if (subscribeRtcStats) {
      stopStats = subscribeRtcStats(onStatsTick);
    }
  };
  const current = getCurrent();
  if (current) {
    const cached = getLatestRtcStats?.(current);
    if (cached) applyReceiverReport(current, cached);
    else current.pc.getStats().then((report) => applyReceiverReport(current, report)).catch((error) => {
      if (current === getCurrent() && panel.open && details.isConnected) receiver.textContent = error.message;
    });
  }

  return {
    syncDataSaverUi,
    dispose() {
      stopStats?.();
      stopStats = null;
      clearTimeout(relayCopyTimer);
      relayCopyTimer = null;
    },
  };
}
