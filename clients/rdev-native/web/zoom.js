function watchDensity(getDpr, onChange) {
  const query = matchMedia('(resolution: ' + getDpr() + 'dppx)');
  query.addEventListener(
    'change',
    () => {
      onChange();
      watchDensity(getDpr, onChange);
    },
    { once: true },
  );
}

// Only the video moves. The same cached rectangle maps local input to the remote desktop.
export function createZoom(stage, video) {
  let viewport, frame, baseWidth, baseHeight, savedZoom = null;
  const frameObj = { left: 0, top: 0, width: 0, height: 0 };
  const savedZoomObj = { pixelRatio: 0, u: 0.5, v: 0.5, sourceWidth: 0, sourceHeight: 0 };
  let scale = 1,
    maxScale = 1,
    dpr = 1,
    sourceWidth = 0,
    sourceHeight = 0,
    lastPlacedScale = NaN,
    lastPlacedX = NaN,
    lastPlacedY = NaN,
    keyboardInset = 0,
    keyboardMargin = 0,
    autoKbShiftY = 0,
    kbAnchorNormY = null,
    kbUserPanned = false,
    kbPanTimer = null,
    cachedTopSlack = null,
    cachedBottomSlack = null;

  const toolbarEl = typeof document !== 'undefined' ? document.getElementById('toolbar') : null;
  const mouseDockEl = typeof document !== 'undefined' ? document.getElementById('mouseDock') : null;
  const dockKeyboardEl = typeof document !== 'undefined' ? document.getElementById('dockKeyboard') : null;

  function invalidateSlacks() {
    cachedTopSlack = null;
    cachedBottomSlack = null;
  }

  function isTouchMode() {
    return Boolean(typeof document !== 'undefined' && document.body?.classList?.contains('touch-mode'));
  }

  function getTopSlack() {
    if (!isTouchMode() || !viewport) return 0;
    if (cachedTopSlack !== null) return cachedTopSlack;
    const maxSlack = Math.max(56, viewport.height * 0.22);
    let slack = 56;
    if (toolbarEl && !toolbarEl.hidden && !toolbarEl.classList.contains('collapsed')) {
      const r = toolbarEl.getBoundingClientRect();
      if (r.height > 0) {
        slack = Math.max(56, Math.min(maxSlack, r.bottom - viewport.top + 12));
      }
    }
    cachedTopSlack = slack;
    return slack;
  }

  function getBottomSlack() {
    if (!isTouchMode() || !viewport) return 0;
    if (cachedBottomSlack !== null) return cachedBottomSlack;
    const maxSlack = Math.max(72, viewport.height * 0.25);
    const viewBottom = viewport.top + viewport.height;
    let inset = 0;
    if (mouseDockEl && !mouseDockEl.hidden && !mouseDockEl.classList.contains('dock-hidden')) {
      const r = mouseDockEl.getBoundingClientRect();
      if (r.height > 0) inset = Math.max(inset, viewBottom - r.top);
    }
    if (dockKeyboardEl && !dockKeyboardEl.hidden && !dockKeyboardEl.classList.contains('dock-hidden')) {
      const r = dockKeyboardEl.getBoundingClientRect();
      if (r.height > 0) inset = Math.max(inset, viewBottom - r.top);
    }
    cachedBottomSlack = inset > 0 ? Math.max(72, Math.min(maxSlack, inset + 12)) : 72;
    return cachedBottomSlack;
  }

  function overscrollFactor(s) {
    return s > 1 ? Math.min(1, (s - 1) / 0.5) : 0;
  }

  function effectiveBottomSlack(s) {
    const kbSlack = keyboardInset > 0 ? keyboardInset + keyboardMargin : 0;
    return Math.max(getBottomSlack() * overscrollFactor(s), kbSlack);
  }

  function clearKbPan() {
    if (kbPanTimer) {
      clearTimeout(kbPanTimer);
      kbPanTimer = null;
    }
    video.classList?.remove('kb-pan');
  }

  function startKbPan() {
    clearKbPan();
    video.classList?.add('kb-pan');
    kbPanTimer = setTimeout(() => {
      kbPanTimer = null;
      video.classList?.remove('kb-pan');
    }, 240);
    kbPanTimer?.unref?.();
  }

  function getSideSlack() {
    if (!isTouchMode() || !viewport) return 0;
    return Math.min(36, viewport.width * 0.12);
  }

  function boundsX(viewLength, imageLength, s) {
    const slack = getSideSlack() * overscrollFactor(s);
    const centered = (viewLength - imageLength) / 2;
    return [Math.min(centered, viewLength - imageLength - slack), Math.max(centered, slack)];
  }

  function boundsY(viewLength, imageLength, s) {
    const centered = (viewLength - imageLength) / 2;
    return [
      Math.min(centered, viewLength - imageLength - effectiveBottomSlack(s)),
      Math.max(centered, getTopSlack() * overscrollFactor(s)),
    ];
  }

  function clampAxis(start, [min, max]) {
    return Math.max(min, Math.min(max, start));
  }

  function offsetX(start, viewLength, imageLength, s) {
    return clampAxis(start, boundsX(viewLength, imageLength, s));
  }

  function offsetY(start, viewLength, imageLength, s) {
    return clampAxis(start, boundsY(viewLength, imageLength, s));
  }

  let onChange = null;
  let settleRaf = 0,
    settleLastTs = 0,
    settleTx = 0,
    settleTy = 0,
    settleTs = 1,
    settleUx = 0,
    settleUy = 0,
    settleUs = 0,
    settleVx = 0,
    settleVy = 0,
    settleVs = 0;
  const SPRING_W = 18;

  function stopSettle() {
    if (settleRaf) {
      cancelAnimationFrame(settleRaf);
      settleRaf = 0;
    }
    settleLastTs = 0;
  }

  function elasticScale(requested) {
    if (requested < 1) {
      const over = 1 - requested;
      return Math.max(0.8, 1 - (0.2 * over) / (over + 0.35));
    }
    if (requested > maxScale) {
      const over = (requested - maxScale) / maxScale;
      return maxScale * (1 + (0.2 * over) / (over + 0.45));
    }
    return requested;
  }

  function elasticClamp(val, min, max) {
    if (val < min) {
      const over = min - val;
      return min - (90 * over) / (over + 180);
    }
    if (val > max) {
      const over = val - max;
      return max + (90 * over) / (over + 180);
    }
    return val;
  }

  function applyTransform(nextScale, x, y) {
    const width = baseWidth * nextScale;
    const height = baseHeight * nextScale;
    if (frame && nextScale === lastPlacedScale && x === lastPlacedX && y === lastPlacedY) {
      return;
    }
    scale = nextScale;
    lastPlacedScale = nextScale;
    lastPlacedX = x;
    lastPlacedY = y;
    frameObj.left = viewport.left + x;
    frameObj.top = viewport.top + y;
    frameObj.width = width;
    frameObj.height = height;
    frame = frameObj;
    video.style.transform = 'translate3d(' + x + 'px,' + y + 'px,0) scale(' + scale + ')';
    if (scale > 1) {
      const midX = viewport.left + viewport.width / 2;
      const midY = viewport.top + viewport.height / 2;
      const shift = keyboardInset > 0 && !kbUserPanned ? autoKbShiftY : 0;
      savedZoomObj.pixelRatio = (frame.width / sourceWidth) * dpr;
      savedZoomObj.u = (midX - frame.left) / frame.width;
      savedZoomObj.v = (midY - (frame.top - shift)) / frame.height;
      savedZoomObj.sourceWidth = sourceWidth;
      savedZoomObj.sourceHeight = sourceHeight;
      savedZoom = savedZoomObj;
    } else {
      savedZoom = null;
    }
    onChange?.();
  }

  function place(requested, u, v, pointX, pointY, elastic = false) {
    stopSettle();
    const nextScale = elastic ? elasticScale(requested) : Math.max(1, Math.min(maxScale, requested));
    const width = baseWidth * nextScale;
    const height = baseHeight * nextScale;
    const rawX = pointX - viewport.left - u * width;
    const rawY = pointY - viewport.top - v * height;
    let x, y;
    if (elastic) {
      const clampedS = Math.max(1, Math.min(maxScale, nextScale));
      const [minX, maxX] = boundsX(viewport.width, width, clampedS);
      const [minY, maxY] = boundsY(viewport.height, height, clampedS);
      x = elasticClamp(rawX, minX, maxX);
      y = elasticClamp(rawY, minY, maxY);
    } else {
      x = offsetX(rawX, viewport.width, width, nextScale);
      y = offsetY(rawY, viewport.height, height, nextScale);
    }
    applyTransform(nextScale, x, y);
  }

  function isOutOfBounds() {
    if (!frame || !viewport) return false;
    if (scale < 1 - 0.001 || scale > maxScale + 0.001) return true;
    const x = frame.left - viewport.left;
    const y = frame.top - viewport.top;
    const [minX, maxX] = boundsX(viewport.width, frame.width, scale);
    const [minY, maxY] = boundsY(viewport.height, frame.height, scale);
    return x < minX - 0.5 || x > maxX + 0.5 || y < minY - 0.5 || y > maxY + 0.5;
  }

  function stepSettle(ts) {
    settleRaf = 0;
    if (!frame || !viewport) {
      stopSettle();
      return;
    }
    const dt = settleLastTs ? Math.max(0, (ts - settleLastTs) / 1000) : 1 / 60;
    settleLastTs = ts;
    if (dt > 0) {
      const exp = Math.exp(-SPRING_W * dt);
      const cx2 = settleVx + SPRING_W * settleUx;
      const cy2 = settleVy + SPRING_W * settleUy;
      const cs2 = settleVs + SPRING_W * settleUs;
      const ux = (settleUx + cx2 * dt) * exp;
      const uy = (settleUy + cy2 * dt) * exp;
      const us = (settleUs + cs2 * dt) * exp;
      settleVx = (cx2 - SPRING_W * (settleUx + cx2 * dt)) * exp;
      settleVy = (cy2 - SPRING_W * (settleUy + cy2 * dt)) * exp;
      settleVs = (cs2 - SPRING_W * (settleUs + cs2 * dt)) * exp;
      settleUx = ux;
      settleUy = uy;
      settleUs = us;
    }
    if (
      Math.abs(settleUx) < 0.3 &&
      Math.abs(settleUy) < 0.3 &&
      Math.abs(settleUs) < 0.001 &&
      Math.abs(settleVx) < 8 &&
      Math.abs(settleVy) < 8 &&
      Math.abs(settleVs) < 0.02
    ) {
      stopSettle();
      applyTransform(settleTs, settleTx, settleTy);
      return;
    }
    applyTransform(Math.max(0.75, settleTs + settleUs), settleTx + settleUx, settleTy + settleUy);
    settleRaf = requestAnimationFrame(stepSettle);
  }

  function settle(vx = 0, vy = 0) {
    stopSettle();
    if (!frame || !viewport) return false;
    const targetScale = Math.max(1, Math.min(maxScale, scale));
    const midX = viewport.left + viewport.width / 2;
    const midY = viewport.top + viewport.height / 2;
    const u = (midX - frame.left) / frame.width;
    const v = (midY - frame.top) / frame.height;
    const tw = baseWidth * targetScale;
    const th = baseHeight * targetScale;
    const tx = offsetX(midX - viewport.left - u * tw, viewport.width, tw, targetScale);
    const ty = offsetY(midY - viewport.top - v * th, viewport.height, th, targetScale);
    const ux = frame.left - viewport.left - tx;
    const uy = frame.top - viewport.top - ty;
    const us = scale - targetScale;
    if (
      Math.abs(ux) < 0.25 &&
      Math.abs(uy) < 0.25 &&
      Math.abs(us) < 0.001 &&
      Math.abs(vx) < 10 &&
      Math.abs(vy) < 10
    ) {
      applyTransform(targetScale, tx, ty);
      return false;
    }
    settleTx = tx;
    settleTy = ty;
    settleTs = targetScale;
    settleUx = ux;
    settleUy = uy;
    settleUs = us;
    settleVx = vx;
    settleVy = vy;
    settleVs = 0;
    settleLastTs = 0;
    settleRaf = requestAnimationFrame(stepSettle);
    return true;
  }

  function center(rect) {
    return { x: rect.left + rect.width / 2, y: rect.top + rect.height / 2 };
  }

  function measure() {
    stopSettle();
    invalidateSlacks();
    lastPlacedScale = NaN;
    lastPlacedX = NaN;
    lastPlacedY = NaN;
    const next = stage.getBoundingClientRect();
    if (!next.width || !next.height || !video.videoWidth || !video.videoHeight) {
      frame = null;
      scale = maxScale = 1;
      onChange?.();
      return;
    }
    let u = 0.5,
      v = 0.5,
      pixelRatio = 0;
    const prevAutoShiftY = keyboardInset > 0 && !kbUserPanned ? autoKbShiftY : 0;
    const prevFrameHeight = frame ? frame.height : 0;
    const prevShiftNorm = prevFrameHeight > 0 ? prevAutoShiftY / prevFrameHeight : 0;
    if (frame) {
      const oldCenter = center(viewport);
      u = (oldCenter.x - frame.left) / frame.width;
      v = (oldCenter.y - (frame.top - prevAutoShiftY)) / frame.height;
      pixelRatio = scale > 1 ? (frame.width / sourceWidth) * dpr : 0;
    } else if (
      savedZoom &&
      savedZoom.sourceWidth === video.videoWidth &&
      savedZoom.sourceHeight === video.videoHeight
    ) {
      ({ u, v, pixelRatio } = savedZoom);
    } else {
      savedZoom = null;
    }
    viewport = next;
    dpr = window.devicePixelRatio;
    sourceWidth = video.videoWidth;
    sourceHeight = video.videoHeight;
    const fit = Math.min(next.width / sourceWidth, next.height / sourceHeight);
    maxScale = Math.max(5, 2 / (fit * dpr));
    baseWidth = sourceWidth * fit;
    baseHeight = sourceHeight * fit;
    video.style.width = baseWidth + 'px';
    video.style.height = baseHeight + 'px';
    clearKbPan();
    autoKbShiftY = 0;
    const nextScale = pixelRatio ? pixelRatio / (fit * dpr) : 1;
    if (keyboardInset > 0 && !kbUserPanned && (kbAnchorNormY !== null || prevShiftNorm !== 0)) {
      const savedInset = keyboardInset;
      const savedMargin = keyboardMargin;
      keyboardInset = 0;
      keyboardMargin = 0;
      const clampedScale = Math.max(1, Math.min(maxScale, nextScale));
      const newHeight = baseHeight * clampedScale;
      const mid = center(next);
      const clampedBaseY = offsetY(mid.y - next.top - v * newHeight, next.height, newHeight, clampedScale);
      keyboardInset = savedInset;
      keyboardMargin = savedMargin;
      let desiredShift = prevShiftNorm * newHeight;
      if (kbAnchorNormY !== null) {
        const baseAnchorY = next.top + clampedBaseY + kbAnchorNormY * newHeight;
        const safeBottom = next.top + next.height - keyboardInset - keyboardMargin;
        desiredShift = baseAnchorY > safeBottom ? safeBottom - baseAnchorY : 0;
      }
      const nextY = offsetY(clampedBaseY + desiredShift, next.height, newHeight, clampedScale);
      autoKbShiftY = nextY - clampedBaseY;
      place(nextScale, u, 0, mid.x, next.top + nextY);
    } else {
      const mid = center(next);
      place(nextScale, u, v, mid.x, mid.y);
    }
  }

  function zoomAt(requested, anchor, target = anchor, elastic = false) {
    if (!frame) return;
    clearKbPan();
    autoKbShiftY = 0;
    kbUserPanned = keyboardInset > 0;
    place(
      requested,
      (anchor.x - frame.left) / frame.width,
      (anchor.y - frame.top) / frame.height,
      target.x,
      target.y,
      elastic,
    );
  }

  function setKeyboardInset(px, anchorClientY, marginPx) {
    const next = Math.max(0, Number(px) || 0);
    const defaultMargin = Number.isFinite(anchorClientY) ? 36 : 0;
    const margin = Math.max(0, marginPx === undefined ? defaultMargin : Number(marginPx) || 0);
    const prev = keyboardInset;
    const prevMargin = keyboardMargin;
    if (next === prev && (next === 0 || margin === prevMargin) && anchorClientY == null) return;
    keyboardInset = next;
    keyboardMargin = next > 0 ? margin : 0;
    if (!frame || !viewport) return;

    const curY = frame.top - viewport.top;
    let targetTop = frame.top;
    let baseY = curY - autoKbShiftY;
    if (next === 0) {
      if (prev > 0 && autoKbShiftY !== 0 && !kbUserPanned) {
        targetTop = frame.top - autoKbShiftY;
      }
      autoKbShiftY = 0;
      kbAnchorNormY = null;
      kbUserPanned = false;
    } else {
      if (prev === 0) {
        autoKbShiftY = 0;
        kbAnchorNormY = null;
        kbUserPanned = false;
        baseY = curY;
      }
      if (!kbUserPanned && Number.isFinite(anchorClientY)) {
        const baseTop = frame.top - autoKbShiftY;
        const baseAnchorY = anchorClientY - autoKbShiftY;
        kbAnchorNormY = frame.height > 0 ? (baseAnchorY - baseTop) / frame.height : null;
        const safeBottom = viewport.top + viewport.height - next - margin;
        const neededShift = baseAnchorY > safeBottom ? safeBottom - baseAnchorY : 0;
        targetTop = baseTop + neededShift;
      }
    }
    const nextY = offsetY(targetTop - viewport.top, viewport.height, frame.height, scale);
    if (Math.abs(nextY - curY) > 0.5) {
      if (next > 0 && !kbUserPanned) {
        autoKbShiftY = nextY - baseY;
      }
      startKbPan();
      place(scale, 0, 0, frame.left, viewport.top + nextY);
    }
  }

  const view = {
    get viewport() {
      return viewport;
    },
    get frame() {
      return frame;
    },
    get scale() {
      return scale;
    },
    get isZoomed() {
      return scale > 1;
    },
    get keyboardInset() {
      return keyboardInset;
    },
    zoomAt,
    setKeyboardInset,
    isOutOfBounds,
    settle,
    stopSettle,
    panBy(dx, dy, elastic = false) {
      if (frame && (scale > 1 || keyboardInset > 0)) {
        stopSettle();
        clearKbPan();
        autoKbShiftY = 0;
        kbUserPanned = keyboardInset > 0;
        if (!elastic) {
          place(scale, 0, 0, frame.left + dx, frame.top + dy);
          return;
        }
        const [minX, maxX] = boundsX(viewport.width, frame.width, scale);
        const [minY, maxY] = boundsY(viewport.height, frame.height, scale);
        const curX = frame.left - viewport.left;
        const curY = frame.top - viewport.top;
        let rx = dx;
        let ry = dy;
        if ((curX > maxX && rx > 0) || (curX < minX && rx < 0)) {
          const over = curX > maxX ? curX - maxX : minX - curX;
          rx *= 0.42 / (1 + over / 70);
        }
        if ((curY > maxY && ry > 0) || (curY < minY && ry < 0)) {
          const over = curY > maxY ? curY - maxY : minY - curY;
          ry *= 0.42 / (1 + over / 70);
        }
        const nextX = Math.max(minX - 110, Math.min(maxX + 110, curX + rx));
        const nextY = Math.max(minY - 110, Math.min(maxY + 110, curY + ry));
        applyTransform(scale, nextX, nextY);
      }
    },
    set onChange(fn) {
      onChange = fn;
    },
  };
  new ResizeObserver(measure).observe(stage);
  video.addEventListener('resize', measure);
  video.addEventListener('emptied', measure);
  window.addEventListener('resize', measure);
  window.visualViewport?.addEventListener('resize', invalidateSlacks, { passive: true });
  if (typeof MutationObserver === 'function') {
    const readSlackLayoutSig = () =>
      (isTouchMode() ? 1 : 0) |
      (toolbarEl && !toolbarEl.hidden && !toolbarEl.classList.contains('collapsed') ? 2 : 0) |
      (mouseDockEl && !mouseDockEl.hidden && !mouseDockEl.classList.contains('dock-hidden') ? 4 : 0) |
      (dockKeyboardEl && !dockKeyboardEl.hidden && !dockKeyboardEl.classList.contains('dock-hidden') ? 8 : 0);
    let lastSlackSig = readSlackLayoutSig();
    const slackObserver = new MutationObserver(() => {
      const nextSig = readSlackLayoutSig();
      if (nextSig !== lastSlackSig) {
        lastSlackSig = nextSig;
        invalidateSlacks();
      }
    });
    if (document.body) slackObserver.observe(document.body, { attributes: true, attributeFilter: ['class'] });
    if (toolbarEl) slackObserver.observe(toolbarEl, { attributes: true, attributeFilter: ['class', 'hidden'] });
    if (mouseDockEl) slackObserver.observe(mouseDockEl, { attributes: true, attributeFilter: ['class', 'hidden', 'aria-hidden'] });
    if (dockKeyboardEl) slackObserver.observe(dockKeyboardEl, { attributes: true, attributeFilter: ['class', 'hidden', 'aria-hidden'] });
  }
  toolbarEl?.addEventListener('transitionend', invalidateSlacks, { passive: true });
  mouseDockEl?.addEventListener('transitionend', invalidateSlacks, { passive: true });
  dockKeyboardEl?.addEventListener('transitionend', invalidateSlacks, { passive: true });
  watchDensity(() => window.devicePixelRatio, measure);
  measure();
  return view;
}


export function createDesktopView(stage, video, extent, getHostScale) {
  let viewMode = 'fit';
  let viewport = { left: 0, top: 0, width: 0, height: 0 };
  let imageWidth = 0, imageHeight = 0, imageLeft = 0, imageTop = 0;
  let cachedFrame = null, cachedScrollLeft = 0, cachedScrollTop = 0;
  let appliedW = -1, appliedH = -1, appliedL = -1, appliedT = -1;
  stage.classList.add('desktopView');
  extent.hidden = false;

  function currentDpr() {
    const raw = window.devicePixelRatio;
    return Number.isFinite(raw) && raw > 0 ? raw : 1;
  }

  function currentHostScale() {
    if (typeof getHostScale !== 'function') return 1;
    const raw = Number(getHostScale());
    return Number.isFinite(raw) && raw > 0 ? raw : 1;
  }

  function scrollbarSize(boundsSize, offsetSize, clientSize) {
    if (Number.isFinite(offsetSize) && Number.isFinite(clientSize)) {
      return Math.max(0, offsetSize - clientSize);
    }
    if (Number.isFinite(clientSize)) {
      return Math.max(0, Math.round(boundsSize) - clientSize);
    }
    return 0;
  }

  function snapCenter(view, image, dpr) {
    const gap = Math.round((view - image) * dpr);
    return gap > 1 ? Math.floor(gap / 2) / dpr : 0;
  }

  function applyLayout(w, h, l, t) {
    if (w === appliedW && h === appliedH && l === appliedL && t === appliedT) return;
    appliedW = w;
    appliedH = h;
    appliedL = l;
    appliedT = t;
    extent.style.width = w + 'px';
    extent.style.height = h + 'px';
    video.style.width = w + 'px';
    video.style.height = h + 'px';
    video.style.transform = 'translate(' + l + 'px,' + t + 'px)';
  }

  function measure() {
    const bounds = stage.getBoundingClientRect();
    const offsetWidth = stage.offsetWidth;
    const offsetHeight = stage.offsetHeight;
    const clientWidth = stage.clientWidth;
    const clientHeight = stage.clientHeight;
    const videoWidth = video.videoWidth;
    const videoHeight = video.videoHeight;
    const dpr = currentDpr();
    const width = Math.max(0, bounds.width - scrollbarSize(bounds.width, offsetWidth, clientWidth));
    const height = Math.max(0, bounds.height - scrollbarSize(bounds.height, offsetHeight, clientHeight));
    viewport = { left: bounds.left, top: bounds.top, width, height };
    if (!width || !height || !videoWidth || !videoHeight) {
      imageWidth = 0;
      imageHeight = 0;
      imageLeft = 0;
      imageTop = 0;
      cachedFrame = null;
      applyLayout(0, 0, 0, 0);
      return;
    }
    const scale = viewMode === 'actual'
      ? Math.max(1, Math.round(dpr / currentHostScale())) / dpr
      : Math.min(width / videoWidth, height / videoHeight);
    imageWidth = videoWidth * scale;
    imageHeight = videoHeight * scale;
    imageLeft = snapCenter(width, imageWidth, dpr);
    imageTop = snapCenter(height, imageHeight, dpr);
    cachedScrollLeft = 0;
    cachedScrollTop = 0;
    cachedFrame = {
      left: viewport.left + imageLeft,
      top: viewport.top + imageTop,
      width: imageWidth,
      height: imageHeight,
    };
    applyLayout(imageWidth, imageHeight, imageLeft, imageTop);
  }

  new ResizeObserver(measure).observe(stage);
  video.addEventListener('resize', measure);
  video.addEventListener('emptied', measure);
  window.addEventListener('resize', measure);
  watchDensity(currentDpr, measure);
  measure();
  return {
    get viewport() { return viewport; },
    get frame() {
      if (!imageWidth || !imageHeight) return null;
      if (viewMode !== 'actual') return cachedFrame;
      const sl = stage.scrollLeft || 0;
      const st = stage.scrollTop || 0;
      if (sl !== cachedScrollLeft || st !== cachedScrollTop) {
        cachedScrollLeft = sl;
        cachedScrollTop = st;
        cachedFrame = {
          left: viewport.left + imageLeft - sl,
          top: viewport.top + imageTop - st,
          width: imageWidth,
          height: imageHeight,
        };
      }
      return cachedFrame;
    },
    get viewMode() { return viewMode; },
    setViewMode(next) {
      viewMode = next;
      stage.classList.toggle('actualPixels', next === 'actual');
      stage.scrollTo(0, 0);
      measure();
    },
  };
}
