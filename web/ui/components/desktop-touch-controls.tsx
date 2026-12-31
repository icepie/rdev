import { type RefObject, useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  clamp01,
  clampZoomState,
  keyNameForCode,
  modsFromLatched,
  mouseGain,
  wheelAccel,
  zoomAroundPoint,
  type DesktopTouchAdapter,
  type DesktopTouchMode,
  type DesktopZoomState,
} from "../lib/desktop-touch";
import { cn } from "../lib/utils";

const SPACER = "\u200b";
const INERTIA_FRICTION = 7.5;
const SCROLL_INERTIA_FRICTION = 5.5;
const INERTIA_MIN_SPEED = 140;
const INERTIA_MAX_SPEED = 2800;
const INERTIA_STOP_SPEED = 18;
const INERTIA_MAX_IDLE_MS = 65;
const EDGE_MARGIN = 40;
const EDGE_MIN_SPEED = 140;
const EDGE_MAX_SPEED = 360;

interface DesktopTouchControlsProps {
  active: boolean;
  mode: DesktopTouchMode;
  stageRef: RefObject<HTMLDivElement | null>;
  adapterRef: RefObject<DesktopTouchAdapter | null>;
  hostPlatform: "macos" | "windows" | "linux";
  zoom: DesktopZoomState;
  onZoomChange: (next: DesktopZoomState) => void;
  t: (k: string) => string;
}

interface TouchGestureState {
  count: number;
  kind: "move" | "pair" | "pinch" | "scroll" | "pan";
  direct: boolean;
  start: { x: number; y: number };
  last: { x: number; y: number };
  moved: boolean;
  drag: boolean;
  startSpan: number;
  pinchStartScale: number;
  pinchStartSpan: number;
  target: { x: number; y: number } | null;
  vx: number;
  vy: number;
  lastSpeed: number;
  velTs: number;
}

function touchCenter(touches: TouchList): { x: number; y: number } {
  let x = 0;
  let y = 0;
  for (let i = 0; i < touches.length; i++) {
    x += touches[i].clientX;
    y += touches[i].clientY;
  }
  return { x: x / touches.length, y: y / touches.length };
}

function touchSpan(touches: TouchList): number {
  return Math.hypot(
    touches[1].clientX - touches[0].clientX,
    touches[1].clientY - touches[0].clientY,
  );
}

function isInteractiveOverlayTarget(target: EventTarget | null): boolean {
  if (!(target instanceof Element)) return false;
  return Boolean(
    target.closest(
      "[data-touch-ui], [data-fullscreen-hud], button, a, input, textarea, select, [role='menu'], [role='dialog']",
    ),
  );
}

export function DesktopTouchControls({
  active,
  mode,
  stageRef,
  adapterRef,
  hostPlatform,
  zoom,
  onZoomChange,
  t,
}: DesktopTouchControlsProps) {
  const cursorRef = useRef<HTMLDivElement | null>(null);
  const dockRef = useRef<HTMLDivElement | null>(null);
  const wheelRef = useRef<HTMLDivElement | null>(null);
  const softKbRef = useRef<HTMLTextAreaElement | null>(null);
  const keyBarRef = useRef<HTMLDivElement | null>(null);

  const posRef = useRef({ x: 0.5, y: 0.5 });
  const zoomRef = useRef(zoom);
  zoomRef.current = zoom;
  const modeRef = useRef(mode);
  modeRef.current = mode;
  const onZoomChangeRef = useRef(onZoomChange);
  onZoomChangeRef.current = onZoomChange;

  const heldButtonsRef = useRef(0);
  const hardwarePointerRef = useRef(false);
  const clickPulseTimerRef = useRef<number | null>(null);
  const latchedRef = useRef<Set<string>>(new Set());
  const [latchedList, setLatchedList] = useState<string[]>([]);
  const [kbOpen, setKbOpen] = useState(false);
  const [kbOffset, setKbOffset] = useState(0);
  const [dockDragging, setDockDragging] = useState(false);
  const [heldMouseBtn, setHeldMouseBtn] = useState<0 | 2 | null>(null);
  const [wheelState, setWheelState] = useState<"idle" | "held" | "scrolling">("idle");

  const syncLatchedState = useCallback(() => {
    setLatchedList(Array.from(latchedRef.current));
  }, []);

  const currentMods = useCallback(() => modsFromLatched(latchedRef.current), []);

  const releaseAllLatched = useCallback(() => {
    if (!latchedRef.current.size) return;
    const adapter = adapterRef.current;
    const codes = Array.from(latchedRef.current);
    latchedRef.current.clear();
    syncLatchedState();
    if (!adapter) return;
    const emptyMods = { ctrl: false, alt: false, shift: false, meta: false };
    for (const code of codes) {
      adapter.keyUp(code, keyNameForCode(code), emptyMods);
    }
  }, [adapterRef, syncLatchedState]);

  const toggleModifier = useCallback(
    (code: string) => {
      const adapter = adapterRef.current;
      if (!adapter) return;
      if (latchedRef.current.has(code)) {
        latchedRef.current.delete(code);
        syncLatchedState();
        adapter.keyUp(code, keyNameForCode(code), currentMods());
      } else {
        latchedRef.current.add(code);
        syncLatchedState();
        adapter.keyDown(code, keyNameForCode(code), currentMods());
      }
    },
    [adapterRef, currentMods, syncLatchedState],
  );

  const tapKey = useCallback(
    (code: string) => {
      const adapter = adapterRef.current;
      if (!adapter) return;
      const mods = currentMods();
      const key = keyNameForCode(code);
      adapter.keyDown(code, key, mods);
      adapter.keyUp(code, key, mods);
      if (latchedRef.current.size) releaseAllLatched();
    },
    [adapterRef, currentMods, releaseAllLatched],
  );

  const tapCombo = useCallback(
    (modCode: string, keyCode: string) => {
      const adapter = adapterRef.current;
      if (!adapter) return;
      const mods = {
        ctrl: modCode === "ControlLeft",
        alt: modCode === "AltLeft",
        shift: modCode === "ShiftLeft",
        meta: modCode === "MetaLeft",
      };
      adapter.keyDown(modCode, keyNameForCode(modCode), mods);
      adapter.keyDown(keyCode, keyNameForCode(keyCode), mods);
      adapter.keyUp(keyCode, keyNameForCode(keyCode), mods);
      adapter.keyUp(modCode, keyNameForCode(modCode), {
        ctrl: false,
        alt: false,
        shift: false,
        meta: false,
      });
    },
    [adapterRef],
  );

  const renderCursor = useCallback(() => {
    const cursor = cursorRef.current;
    const stage = stageRef.current;
    const adapter = adapterRef.current;
    if (!cursor || !stage || !adapter) return;
    const frame = adapter.getContentRect();
    const viewport = stage.getBoundingClientRect();
    const visible = Boolean(
      active &&
        !hardwarePointerRef.current &&
        modeRef.current === "mouse" &&
        frame &&
        viewport.width > 0 &&
        viewport.height > 0,
    );
    cursor.hidden = !visible;
    if (!visible || !frame) {
      dockRef.current?.classList.remove("cursor-under");
      return;
    }
    const x = frame.left - viewport.left + posRef.current.x * frame.width;
    const y = frame.top - viewport.top + posRef.current.y * frame.height;
    const z = zoomRef.current.scale || 1;
    const cursorScale = 0.42 + 0.58 * Math.min(1, Math.max(0, (z - 1) / 2));
    cursor.style.transform = `translate3d(${x.toFixed(1)}px,${y.toFixed(1)}px,0) scale(${cursorScale.toFixed(3)})`;

    // TailRemote cursor-under transparency when cursor moves behind the mouse dock.
    const dock = dockRef.current;
    if (dock && !dock.classList.contains("dock-hidden")) {
      const r = dock.getBoundingClientRect();
      const cx = viewport.left + x;
      const cy = viewport.top + y;
      let under = cx >= r.left && cx <= r.right && cy >= r.top && cy <= r.bottom;
      if (under) {
        const rx = Math.min(76, r.width / 2);
        const ry = Math.min(76, r.height);
        if (cy < r.top + ry) {
          const leftCx = r.left + rx;
          const rightCx = r.right - rx;
          const archCy = r.top + ry;
          if (cx < leftCx) {
            const dx = (cx - leftCx) / rx;
            const dy = (cy - archCy) / ry;
            under = dx * dx + dy * dy <= 1;
          } else if (cx > rightCx) {
            const dx = (cx - rightCx) / rx;
            const dy = (cy - archCy) / ry;
            under = dx * dx + dy * dy <= 1;
          }
        }
      }
      dock.classList.toggle("cursor-under", under);
    } else {
      dock?.classList.remove("cursor-under");
    }
    if (heldButtonsRef.current !== 0) {
      cursor.classList.add("pressed");
    } else if (!clickPulseTimerRef.current) {
      cursor.classList.remove("pressed");
    }
  }, [active, adapterRef, stageRef]);

  const pulseCursorClick = useCallback(() => {
    const cursor = cursorRef.current;
    if (!cursor || cursor.hidden) return;
    if (clickPulseTimerRef.current) window.clearTimeout(clickPulseTimerRef.current);
    cursor.classList.add("pressed");
    clickPulseTimerRef.current = window.setTimeout(() => {
      clickPulseTimerRef.current = null;
      if (heldButtonsRef.current === 0) cursor.classList.remove("pressed");
    }, 55);
  }, []);

  const panBy = useCallback(
    (dx: number, dy: number) => {
      const stage = stageRef.current;
      if (!stage) return;
      const vp = stage.getBoundingClientRect();
      const next = clampZoomState(
        {
          scale: zoomRef.current.scale,
          tx: zoomRef.current.tx + dx,
          ty: zoomRef.current.ty + dy,
        },
        vp.width,
        vp.height,
      );
      zoomRef.current = next;
      onZoomChangeRef.current(next);
    },
    [stageRef],
  );

  const clampCursorToViewport = useCallback(() => {
    const stage = stageRef.current;
    const adapter = adapterRef.current;
    if (!stage || !adapter) return;
    const frame = adapter.getContentRect();
    if (!frame || frame.width <= 0 || frame.height <= 0) return;
    const vp = stage.getBoundingClientRect();
    const left = Math.max(0, (vp.left - frame.left) / frame.width);
    const right = Math.min(1, (vp.right - frame.left) / frame.width);
    const top = Math.max(0, (vp.top - frame.top) / frame.height);
    const bottom = Math.min(1, (vp.bottom - frame.top) / frame.height);
    posRef.current = {
      x: Math.max(left, Math.min(right, posRef.current.x)),
      y: Math.max(top, Math.min(bottom, posRef.current.y)),
    };
    renderCursor();
  }, [adapterRef, renderCursor, stageRef]);

  const mouseLastTsRef = useRef(0);
  const mouseVelEmaRef = useRef(0);

  const moveRelativeCursor = useCallback(
    (dx: number, dy: number) => {
      const stage = stageRef.current;
      const adapter = adapterRef.current;
      if (!stage || !adapter) return;
      const frame = adapter.getContentRect();
      if (!frame || frame.width <= 0 || frame.height <= 0) return;
      const vp = stage.getBoundingClientRect();
      const now = performance.now();
      const dist = Math.hypot(dx, dy);
      let gain = 1;
      if (dist > 0) {
        const gapMs = mouseLastTsRef.current ? now - mouseLastTsRef.current : 0;
        mouseLastTsRef.current = now;
        if (gapMs > 80) {
          mouseVelEmaRef.current = 0;
        } else if (gapMs > 0) {
          const dtMs = Math.max(4, Math.min(80, gapMs));
          const instSpeed = dist / dtMs;
          mouseVelEmaRef.current =
            mouseVelEmaRef.current > 0
              ? mouseVelEmaRef.current * 0.55 + instSpeed * 0.45
              : instSpeed;
        }
        gain = mouseGain(frame.width, mouseVelEmaRef.current);
      } else {
        mouseLastTsRef.current = now;
        mouseVelEmaRef.current = 0;
      }
      posRef.current = {
        x: clamp01(posRef.current.x + (dx * gain) / frame.width),
        y: clamp01(posRef.current.y + (dy * gain) / frame.height),
      };
      if (zoomRef.current.scale > 1.001 && (dx || dy)) {
        const sx = frame.left + frame.width * posRef.current.x;
        const sy = frame.top + frame.height * posRef.current.y;
        const margin = Math.min(32, vp.width * 0.12, vp.height * 0.12);
        let px = 0;
        let py = 0;
        if (sx < vp.left + margin) px = vp.left + margin - sx;
        else if (sx > vp.right - margin) px = vp.right - margin - sx;
        if (sy < vp.top + margin) py = vp.top + margin - sy;
        else if (sy > vp.bottom - margin) py = vp.bottom - margin - sy;
        if (px || py) panBy(px, py);
      }
      renderCursor();
      adapter.movePointer(posRef.current.x, posRef.current.y, currentMods());
    },
    [adapterRef, currentMods, panBy, renderCursor, stageRef],
  );

  const pointAtClient = useCallback(
    (clientX: number, clientY: number, clampOutside = false): { x: number; y: number } | null => {
      const adapter = adapterRef.current;
      if (!adapter) return null;
      const frame = adapter.getContentRect();
      if (!frame || frame.width <= 0 || frame.height <= 0) return null;
      const rx = (clientX - frame.left) / frame.width;
      const ry = (clientY - frame.top) / frame.height;
      if (!clampOutside && (rx < 0 || rx > 1 || ry < 0 || ry > 1)) return null;
      return { x: clamp01(rx), y: clamp01(ry) };
    },
    [adapterRef],
  );

  // Sync virtual cursor position when zoom / mode / resize changes.
  useEffect(() => {
    renderCursor();
  }, [active, mode, zoom, renderCursor]);

  useEffect(() => {
    if (!active) return;
    const onResize = () => renderCursor();
    const onHardwarePointer = (e: PointerEvent) => {
      if (e.pointerType === "mouse" && !hardwarePointerRef.current) {
        hardwarePointerRef.current = true;
        renderCursor();
      }
    };
    window.addEventListener("resize", onResize, { passive: true });
    window.addEventListener("pointermove", onHardwarePointer, { passive: true });
    return () => {
      window.removeEventListener("resize", onResize);
      window.removeEventListener("pointermove", onHardwarePointer);
    };
  }, [active, renderCursor]);

  // Main stage touch gesture handler (TailRemote-style).
  useEffect(() => {
    const stage = stageRef.current;
    if (!active || !stage) return;

    let gesture: TouchGestureState | null = null;
    let holdTimer = 0;
    let inertiaRaf = 0;
    let inertiaKind: "" | "pan" | "scroll" = "";
    let inertiaLastTs = 0;
    let inertiaVx = 0;
    let inertiaVy = 0;
    let edgePanRaf = 0;
    let edgePanLastTs = 0;

    const clearHold = () => {
      if (holdTimer) {
        window.clearTimeout(holdTimer);
        holdTimer = 0;
      }
    };

    const stopInertia = () => {
      if (inertiaRaf) {
        cancelAnimationFrame(inertiaRaf);
        inertiaRaf = 0;
      }
      inertiaKind = "";
      inertiaLastTs = 0;
      inertiaVx = 0;
      inertiaVy = 0;
    };

    const stopEdgePan = () => {
      if (edgePanRaf) {
        cancelAnimationFrame(edgePanRaf);
        edgePanRaf = 0;
      }
      edgePanLastTs = 0;
    };

    const edgeAxisVelocity = (coord: number, low: number, high: number) => {
      const distLow = coord - low;
      if (distLow < EDGE_MARGIN) {
        return EDGE_MIN_SPEED + (EDGE_MAX_SPEED - EDGE_MIN_SPEED) * clamp01(1 - distLow / EDGE_MARGIN);
      }
      const distHigh = high - coord;
      if (distHigh < EDGE_MARGIN) {
        return -(EDGE_MIN_SPEED + (EDGE_MAX_SPEED - EDGE_MIN_SPEED) * clamp01(1 - distHigh / EDGE_MARGIN));
      }
      return 0;
    };

    const stepEdgePan = (ts: number) => {
      edgePanRaf = 0;
      if (!gesture || !gesture.direct || !gesture.drag || zoomRef.current.scale <= 1.001) {
        edgePanLastTs = 0;
        return;
      }
      const vp = stage.getBoundingClientRect();
      const vx = edgeAxisVelocity(gesture.last.x, vp.left, vp.right);
      const vy = edgeAxisVelocity(gesture.last.y, vp.top, vp.bottom);
      if (!vx && !vy) {
        edgePanLastTs = 0;
        return;
      }
      const dt = edgePanLastTs ? Math.min(0.05, Math.max(0, (ts - edgePanLastTs) / 1000)) : 1 / 60;
      edgePanLastTs = ts;
      if (dt > 0) {
        panBy(vx * dt, vy * dt);
        const next = pointAtClient(gesture.last.x, gesture.last.y, true);
        if (next) {
          posRef.current = next;
          adapterRef.current?.movePointer(next.x, next.y, currentMods());
        }
      }
      edgePanRaf = requestAnimationFrame(stepEdgePan);
    };

    const updateEdgePan = () => {
      if (!gesture || !gesture.direct || !gesture.drag || zoomRef.current.scale <= 1.001) {
        stopEdgePan();
        return;
      }
      const vp = stage.getBoundingClientRect();
      const vx = edgeAxisVelocity(gesture.last.x, vp.left, vp.right);
      const vy = edgeAxisVelocity(gesture.last.y, vp.top, vp.bottom);
      if (!vx && !vy) {
        stopEdgePan();
        return;
      }
      if (!edgePanRaf) {
        edgePanLastTs = 0;
        edgePanRaf = requestAnimationFrame(stepEdgePan);
      }
    };

    const trackVelocity = (g: TouchGestureState, dx: number, dy: number) => {
      const now = performance.now();
      const dt = (now - g.velTs) / 1000;
      if (dt > 0.001) {
        const ivx = dx / dt;
        const ivy = dy / dt;
        g.lastSpeed = Math.hypot(ivx, ivy);
        if (dt > 0.08) {
          g.vx = ivx;
          g.vy = ivy;
        } else {
          const alpha = Math.min(1, dt / 0.03);
          g.vx = g.vx * (1 - alpha) + ivx * alpha;
          g.vy = g.vy * (1 - alpha) + ivy * alpha;
        }
        g.velTs = now;
      }
    };

    const stepInertia = (ts: number) => {
      inertiaRaf = 0;
      if (!inertiaKind || (inertiaKind === "pan" && zoomRef.current.scale <= 1.001)) {
        stopInertia();
        return;
      }
      const dt = inertiaLastTs ? Math.max(0, Math.min(0.05, (ts - inertiaLastTs) / 1000)) : 1 / 60;
      inertiaLastTs = ts;
      const friction = inertiaKind === "scroll" ? SCROLL_INERTIA_FRICTION : INERTIA_FRICTION;
      const decay = Math.exp(-friction * dt);
      const scale = (1 - decay) / friction;
      const stepX = inertiaVx * scale;
      const stepY = inertiaVy * scale;
      if (inertiaKind === "scroll") {
        if (Math.hypot(stepX, stepY) >= 0.05) {
          adapterRef.current?.wheel(
            -stepX,
            -stepY,
            posRef.current.x,
            posRef.current.y,
            currentMods(),
          );
        }
      } else {
        panBy(stepX, stepY);
      }
      inertiaVx *= decay;
      inertiaVy *= decay;
      if (Math.hypot(inertiaVx, inertiaVy) < INERTIA_STOP_SPEED) {
        stopInertia();
        return;
      }
      inertiaRaf = requestAnimationFrame(stepInertia);
    };

    const startInertia = (kind: "pan" | "scroll", vx: number, vy: number) => {
      const speed = Math.hypot(vx, vy);
      if (speed < INERTIA_MIN_SPEED) return;
      if (kind === "pan" && zoomRef.current.scale <= 1.001) return;
      if (speed > INERTIA_MAX_SPEED) {
        const cap = INERTIA_MAX_SPEED / speed;
        vx *= cap;
        vy *= cap;
      }
      inertiaKind = kind;
      inertiaVx = vx;
      inertiaVy = vy;
      inertiaLastTs = 0;
      if (!inertiaRaf) inertiaRaf = requestAnimationFrame(stepInertia);
    };

    const endDrag = () => {
      stopEdgePan();
      clearHold();
      if (gesture?.drag) {
        heldButtonsRef.current &= ~1;
        adapterRef.current?.buttonUp(0, posRef.current.x, posRef.current.y, currentMods());
        renderCursor();
      }
    };

    const onTouchStart = (event: TouchEvent) => {
      if (isInteractiveOverlayTarget(event.target)) return;
      const adapter = adapterRef.current;
      if (!adapter || !adapter.getContentRect()) return;
      if (hardwarePointerRef.current) {
        hardwarePointerRef.current = false;
        renderCursor();
      }
      if (event.cancelable) event.preventDefault();
      stopInertia();
      endDrag();
      const touches = event.targetTouches;
      const count = touches.length;
      if (!count) return;
      const p = touchCenter(touches);
      const direct = modeRef.current === "direct" && heldButtonsRef.current === 0;
      const now = performance.now();
      gesture = {
        count,
        kind: count >= 3 ? "pan" : count === 2 ? "pair" : "move",
        direct,
        start: p,
        last: p,
        moved: false,
        drag: false,
        startSpan: count === 2 ? touchSpan(touches) : 0,
        pinchStartScale: zoomRef.current.scale,
        pinchStartSpan: count === 2 ? touchSpan(touches) : 0,
        target: direct ? pointAtClient(p.x, p.y) : { ...posRef.current },
        vx: 0,
        vy: 0,
        lastSpeed: 0,
        velTs: now,
      };
      if (count === 2) {
        if (gesture.target) posRef.current = gesture.target;
      } else if (count === 1) {
        if (direct) {
          if (gesture.target) {
            posRef.current = gesture.target;
            holdTimer = window.setTimeout(() => {
              if (!gesture || !gesture.direct || gesture.moved || heldButtonsRef.current) return;
              gesture.drag = true;
              heldButtonsRef.current |= 1;
              adapter.movePointer(posRef.current.x, posRef.current.y, currentMods());
              adapter.buttonDown(0, posRef.current.x, posRef.current.y, currentMods());
              try {
                navigator.vibrate?.(10);
              } catch {
                /* ignore */
              }
            }, 380);
          }
        } else {
          renderCursor();
          adapter.movePointer(posRef.current.x, posRef.current.y, currentMods());
          if (!heldButtonsRef.current) {
            holdTimer = window.setTimeout(() => {
              if (!gesture || gesture.moved) return;
              gesture.drag = true;
              heldButtonsRef.current |= 1;
              adapter.buttonDown(0, posRef.current.x, posRef.current.y, currentMods());
              renderCursor();
              try {
                navigator.vibrate?.(10);
              } catch {
                /* ignore */
              }
            }, 450);
          }
        }
      }
    };

    const onTouchMove = (event: TouchEvent) => {
      if (!gesture) return;
      if (event.cancelable) event.preventDefault();
      const touches = event.targetTouches;
      if (touches.length !== gesture.count) {
        stopEdgePan();
        return;
      }
      const p = touchCenter(touches);
      const dx = p.x - gesture.last.x;
      const dy = p.y - gesture.last.y;
      const travel = Math.hypot(dx, dy);

      if (gesture.count === 2) {
        const distance = touchSpan(touches);
        if (gesture.kind === "pair") {
          const totalSpread = Math.abs(distance - gesture.startSpan);
          const totalTravel = Math.hypot(p.x - gesture.start.x, p.y - gesture.start.y);
          if (Math.max(totalSpread, totalTravel) < 12) return;
          gesture.kind =
            totalSpread >= totalTravel * 0.7 && totalSpread >= 10 ? "pinch" : "scroll";
          if (gesture.kind === "pinch") {
            gesture.pinchStartScale = zoomRef.current.scale;
            gesture.pinchStartSpan = distance;
          }
        }
        if (gesture.kind === "pinch" && gesture.pinchStartSpan > 0) {
          const vp = stage.getBoundingClientRect();
          const nextScale = (gesture.pinchStartScale * distance) / gesture.pinchStartSpan;
          const next = zoomAroundPoint(
            zoomRef.current,
            nextScale,
            gesture.last.x - vp.left,
            gesture.last.y - vp.top,
            dx,
            dy,
            vp.width,
            vp.height,
          );
          zoomRef.current = next;
          onZoomChangeRef.current(next);
          if (!gesture.direct) clampCursorToViewport();
        } else {
          adapterRef.current?.wheel(
            -dx,
            -dy,
            posRef.current.x,
            posRef.current.y,
            currentMods(),
          );
          trackVelocity(gesture, dx, dy);
        }
      } else {
        if (!gesture.moved && !gesture.drag && travel < 3) return;
        clearHold();
        if (gesture.kind === "pan" || (gesture.direct && !gesture.drag && zoomRef.current.scale > 1.001)) {
          panBy(dx, dy);
          if (gesture.direct && gesture.count === 1) trackVelocity(gesture, dx, dy);
        } else if (gesture.direct) {
          const next = pointAtClient(p.x, p.y, true);
          if (next) {
            posRef.current = next;
            adapterRef.current?.movePointer(next.x, next.y, currentMods());
          }
        } else {
          moveRelativeCursor(dx, dy);
        }
      }
      gesture.moved = true;
      gesture.last = p;
      if (gesture.direct && gesture.drag) updateEdgePan();
    };

    const onTouchEnd = (event: TouchEvent) => {
      if (!gesture) return;
      if (event.cancelable) event.preventDefault();
      stopEdgePan();
      clearHold();
      if (event.targetTouches.length > 0) return;

      const adapter = adapterRef.current;
      if (gesture.drag) {
        endDrag();
      } else if (gesture.kind === "pinch" || gesture.kind === "pan") {
        if (!gesture.direct) {
          clampCursorToViewport();
          adapter?.movePointer(posRef.current.x, posRef.current.y, currentMods());
        }
      } else if (!gesture.moved) {
        const mods = currentMods();
        if (gesture.direct && gesture.target) {
          posRef.current = gesture.target;
          adapter?.movePointer(posRef.current.x, posRef.current.y, mods);
        }
        if (!gesture.direct || gesture.target) {
          const button: 0 | 2 = gesture.count === 2 ? 2 : 0;
          pulseCursorClick();
          adapter?.buttonDown(button, posRef.current.x, posRef.current.y, mods);
          adapter?.buttonUp(button, posRef.current.x, posRef.current.y, mods);
          if (latchedRef.current.size) releaseAllLatched();
        }
      } else if (gesture.kind === "scroll") {
        if (
          gesture.lastSpeed >= INERTIA_MIN_SPEED &&
          performance.now() - gesture.velTs <= INERTIA_MAX_IDLE_MS
        ) {
          startInertia("scroll", gesture.vx, gesture.vy);
        }
      } else if (gesture.direct && !gesture.drag && gesture.count === 1 && zoomRef.current.scale > 1.001) {
        if (
          gesture.lastSpeed >= INERTIA_MIN_SPEED &&
          performance.now() - gesture.velTs <= INERTIA_MAX_IDLE_MS
        ) {
          startInertia("pan", gesture.vx, gesture.vy);
        }
      }
      gesture = null;
    };

    const onTouchCancel = () => {
      stopInertia();
      endDrag();
      gesture = null;
    };

    stage.addEventListener("touchstart", onTouchStart, { passive: false });
    stage.addEventListener("touchmove", onTouchMove, { passive: false });
    stage.addEventListener("touchend", onTouchEnd, { passive: false });
    stage.addEventListener("touchcancel", onTouchCancel);
    return () => {
      stopInertia();
      stopEdgePan();
      clearHold();
      stage.removeEventListener("touchstart", onTouchStart);
      stage.removeEventListener("touchmove", onTouchMove);
      stage.removeEventListener("touchend", onTouchEnd);
      stage.removeEventListener("touchcancel", onTouchCancel);
    };
  }, [
    active,
    adapterRef,
    clampCursorToViewport,
    currentMods,
    moveRelativeCursor,
    panBy,
    pointAtClient,
    pulseCursorClick,
    releaseAllLatched,
    renderCursor,
    stageRef,
  ]);

  // Track visualViewport so the special keybar rides cleanly above the soft keyboard.
  useEffect(() => {
    if (!active) return;
    const syncOffset = () => {
      const vv = window.visualViewport;
      const offset = vv ? Math.max(0, Math.round(window.innerHeight - vv.height - vv.offsetTop)) : 0;
      setKbOffset(offset);
    };
    syncOffset();
    window.addEventListener("resize", syncOffset);
    window.visualViewport?.addEventListener("resize", syncOffset);
    window.visualViewport?.addEventListener("scroll", syncOffset);
    return () => {
      window.removeEventListener("resize", syncOffset);
      window.visualViewport?.removeEventListener("resize", syncOffset);
      window.visualViewport?.removeEventListener("scroll", syncOffset);
    };
  }, [active]);

  // Soft keyboard hidden textarea handlers (TailRemote \u200b spacer technique).
  useEffect(() => {
    const field = softKbRef.current;
    if (!active || !field) return;

    let compTimer = 0;
    const resetField = () => {
      field.value = SPACER;
      try {
        field.setSelectionRange(1, 1);
      } catch {
        /* ignore */
      }
    };

    const flushText = () => {
      const adapter = adapterRef.current;
      const value = field.value.replace(/^\u200b/, "");
      if (value && adapter) {
        if (latchedRef.current.size && /^[a-z\d]$/i.test(value)) {
          const code = /[a-z]/i.test(value)
            ? `Key${value.toUpperCase()}`
            : `Digit${value}`;
          tapKey(code);
        } else {
          adapter.sendText(value);
          if (latchedRef.current.size) releaseAllLatched();
        }
      }
      resetField();
    };

    const onBeforeInput = (event: InputEvent) => {
      if (event.isComposing) return;
      const special: Record<string, string> = {
        deleteContentBackward: "Backspace",
        deleteContentForward: "Delete",
        insertLineBreak: "Enter",
        insertParagraph: "Enter",
      };
      const code = special[event.inputType];
      if (code) {
        if (event.cancelable) event.preventDefault();
        tapKey(code);
      }
    };

    const onInput = (event: Event) => {
      if ((event as InputEvent).isComposing) return;
      flushText();
    };

    const onCompEnd = () => {
      if (compTimer) window.clearTimeout(compTimer);
      compTimer = window.setTimeout(() => {
        compTimer = 0;
        flushText();
      }, 0);
    };

    const onFocus = () => {
      resetField();
      setKbOpen(true);
    };

    const onBlur = () => {
      if (compTimer) {
        window.clearTimeout(compTimer);
        compTimer = 0;
      }
      resetField();
      setKbOpen(false);
    };

    field.addEventListener("beforeinput", onBeforeInput as EventListener);
    field.addEventListener("input", onInput);
    field.addEventListener("compositionend", onCompEnd);
    field.addEventListener("focus", onFocus);
    field.addEventListener("blur", onBlur);
    return () => {
      if (compTimer) window.clearTimeout(compTimer);
      field.removeEventListener("beforeinput", onBeforeInput as EventListener);
      field.removeEventListener("input", onInput);
      field.removeEventListener("compositionend", onCompEnd);
      field.removeEventListener("focus", onFocus);
      field.removeEventListener("blur", onBlur);
    };
  }, [active, adapterRef, releaseAllLatched, tapKey]);

  // Curved Left / Right mouse button drag-and-click handler (TailRemote springy dock).
  const dockDragRef = useRef<{
    code: 0 | 2;
    pointerId: number;
    startX: number;
    startY: number;
    lastX: number;
    lastY: number;
    moved: boolean;
  } | null>(null);

  const onMouseKeyDown = (code: 0 | 2, e: React.PointerEvent<HTMLButtonElement>) => {
    e.preventDefault();
    e.stopPropagation();
    if (dockDragRef.current) return;
    try {
      e.currentTarget.setPointerCapture(e.pointerId);
    } catch {
      /* ignore */
    }
    dockDragRef.current = {
      code,
      pointerId: e.pointerId,
      startX: e.clientX,
      startY: e.clientY,
      lastX: e.clientX,
      lastY: e.clientY,
      moved: false,
    };
    heldButtonsRef.current |= code === 2 ? 2 : 1;
    setHeldMouseBtn(code);
    renderCursor();
    adapterRef.current?.buttonDown(code, posRef.current.x, posRef.current.y, currentMods());
  };

  const onMouseKeyMove = (e: React.PointerEvent<HTMLButtonElement>) => {
    const drag = dockDragRef.current;
    if (!drag || e.pointerId !== drag.pointerId) return;
    e.preventDefault();
    e.stopPropagation();
    const ox = e.clientX - drag.startX;
    const oy = e.clientY - drag.startY;
    if (!drag.moved) {
      if (Math.hypot(ox, oy) < 3) return;
      drag.moved = true;
      setDockDragging(true);
    }
    const dock = dockRef.current;
    if (dock) {
      const tx = (14 * Math.tanh(ox / 60)).toFixed(2);
      const ty = ((oy < 0 ? 6 : 2) * Math.tanh(oy / 50)).toFixed(2);
      dock.style.transition = "none";
      dock.style.transform = `translate3d(calc(-50% + ${tx}px), ${ty}px, 0) scale(var(--dock-scale, 1))`;
    }
    const dx = e.clientX - drag.lastX;
    const dy = e.clientY - drag.lastY;
    drag.lastX = e.clientX;
    drag.lastY = e.clientY;
    moveRelativeCursor(dx, dy);
  };

  const onMouseKeyRelease = (e: React.PointerEvent<HTMLButtonElement>) => {
    const drag = dockDragRef.current;
    if (!drag || e.pointerId !== drag.pointerId) return;
    dockDragRef.current = null;
    if (drag.moved) {
      setDockDragging(false);
      const dock = dockRef.current;
      if (dock) {
        dock.style.transition = "transform 0.28s cubic-bezier(0.22, 1, 0.36, 1)";
        dock.style.transform = "";
      }
    }
    try {
      if (e.currentTarget.hasPointerCapture(e.pointerId)) {
        e.currentTarget.releasePointerCapture(e.pointerId);
      }
    } catch {
      /* ignore */
    }
    heldButtonsRef.current &= ~(drag.code === 2 ? 2 : 1);
    setHeldMouseBtn(null);
    renderCursor();
    adapterRef.current?.buttonUp(drag.code, posRef.current.x, posRef.current.y, currentMods());
    if (latchedRef.current.size) releaseAllLatched();
  };

  // Vertical ridged scroll wheel handler (velocity acceleration + edge hold auto-scroll + middle click tap).
  const wheelDragRef = useRef<{
    pointerId: number;
    startY: number;
    lastY: number;
    currentY: number;
    scrolled: boolean;
    lastMoveAt: number;
    lastEventAt: number;
    lastTickAt: number;
    velEma: number;
    autoRaf: number;
  } | null>(null);
  const wheelOffsetRef = useRef(0);

  const onWheelDown = (e: React.PointerEvent<HTMLDivElement>) => {
    e.preventDefault();
    e.stopPropagation();
    try {
      e.currentTarget.setPointerCapture(e.pointerId);
    } catch {
      /* ignore */
    }
    const now = performance.now();
    setWheelState("held");
    wheelDragRef.current = {
      pointerId: e.pointerId,
      startY: e.clientY,
      lastY: e.clientY,
      currentY: e.clientY,
      scrolled: false,
      lastMoveAt: now,
      lastEventAt: now,
      lastTickAt: now,
      velEma: 0,
      autoRaf: 0,
    };
  };

  const onWheelMove = (e: React.PointerEvent<HTMLDivElement>) => {
    const drag = wheelDragRef.current;
    if (!drag || drag.pointerId !== e.pointerId) return;
    e.preventDefault();
    e.stopPropagation();
    const now = performance.now();
    const dy = e.clientY - drag.lastY;
    drag.currentY = e.clientY;
    if (!drag.scrolled) {
      if (Math.abs(e.clientY - drag.startY) < 4) return;
      drag.scrolled = true;
      setWheelState("scrolling");
      drag.lastTickAt = now;
      const tickHold = (ts: number) => {
        const cur = wheelDragRef.current;
        if (!cur) return;
        const dt = Math.min(0.05, Math.max(0, (ts - cur.lastTickAt) / 1000));
        cur.lastTickAt = ts;
        const offset = cur.currentY - cur.startY;
        const absOffset = Math.abs(offset) * (offset > 0 ? 1.35 : 1);
        if (absOffset >= 20 && ts - cur.lastMoveAt >= 280 && dt > 0) {
          const excess = Math.min(48, absOffset - 20);
          const speed = 110 + excess * 9;
          const step = Math.sign(offset) * speed * dt;
          wheelOffsetRef.current = (wheelOffsetRef.current + step * 0.45) % 600;
          wheelRef.current?.style.setProperty("--wheel-offset", `${wheelOffsetRef.current.toFixed(1)}px`);
          adapterRef.current?.wheel(0, step, posRef.current.x, posRef.current.y, currentMods());
        }
        cur.autoRaf = requestAnimationFrame(tickHold);
      };
      drag.autoRaf = requestAnimationFrame(tickHold);
    }
    const gapMs = now - drag.lastEventAt;
    drag.lastEventAt = now;
    if (gapMs > 90) drag.velEma = 0;
    if (Math.abs(dy) >= 0.5) {
      drag.lastMoveAt = now;
      const dtMs = Math.max(4, Math.min(80, gapMs));
      const inst = Math.abs(dy) / dtMs;
      drag.velEma = drag.velEma > 0 ? drag.velEma * 0.6 + inst * 0.4 : inst;
    }
    drag.lastY = e.clientY;
    wheelOffsetRef.current = (wheelOffsetRef.current + dy) % 600;
    wheelRef.current?.style.setProperty("--wheel-offset", `${wheelOffsetRef.current.toFixed(1)}px`);
    const dirGain = dy > 0 ? 1.45 : 1;
    const accel = wheelAccel(drag.velEma);
    adapterRef.current?.wheel(0, dy * 2.2 * dirGain * accel, posRef.current.x, posRef.current.y, currentMods());
  };

  const endWheel = (e: React.PointerEvent<HTMLDivElement>, triggerTap: boolean) => {
    const drag = wheelDragRef.current;
    if (!drag || drag.pointerId !== e.pointerId) return;
    if (drag.autoRaf) cancelAnimationFrame(drag.autoRaf);
    try {
      if (e.currentTarget.hasPointerCapture(e.pointerId)) {
        e.currentTarget.releasePointerCapture(e.pointerId);
      }
    } catch {
      /* ignore */
    }
    wheelDragRef.current = null;
    setWheelState("idle");
    if (triggerTap && !drag.scrolled) {
      const mods = currentMods();
      adapterRef.current?.buttonDown(1, posRef.current.x, posRef.current.y, mods);
      adapterRef.current?.buttonUp(1, posRef.current.x, posRef.current.y, mods);
    }
  };

  const toggleSoftKeyboard = () => {
    const field = softKbRef.current;
    if (!field) return;
    if (document.activeElement === field) {
      field.blur();
    } else {
      field.value = SPACER;
      field.focus({ preventScroll: true });
    }
  };

  const keyBarConfig = useMemo(() => {
    const mods: readonly [string, string][] =
      hostPlatform === "windows"
        ? [
            ["ControlLeft", "Ctrl"],
            ["MetaLeft", "Win"],
            ["AltLeft", "Alt"],
            ["ShiftLeft", "Shift"],
          ]
        : hostPlatform === "linux"
          ? [
              ["ControlLeft", "Ctrl"],
              ["MetaLeft", "Super"],
              ["AltLeft", "Alt"],
              ["ShiftLeft", "Shift"],
            ]
          : [
              ["ControlLeft", "⌃"],
              ["AltLeft", "⌥"],
              ["MetaLeft", "⌘"],
              ["ShiftLeft", "⇧"],
            ];
    const combos: readonly [string, string, string][] =
      hostPlatform === "macos"
        ? [
            ["MetaLeft", "KeyC", "⌘C"],
            ["MetaLeft", "KeyV", "⌘V"],
          ]
        : [
            ["ControlLeft", "KeyC", "^C"],
            ["ControlLeft", "KeyV", "^V"],
          ];
    return { mods, combos };
  }, [hostPlatform]);

  if (!active) return null;

  const dockHidden = mode !== "mouse" || kbOpen;
  const kbSolo = mode !== "mouse";

  return (
    <>
      {/* Virtual touch cursor (Trackpad / Mouse mode) */}
      <div ref={cursorRef} className="rdev-touch-cursor" aria-hidden="true" hidden>
        <svg viewBox="0 0 24 24" width="24" height="24">
          <path
            d="M4 2.5L4 19.2L8.4 14.9L11.6 21.4L14.2 20.1L11 13.7L17.2 13.7Z"
            fill="#111114"
            stroke="#ffffff"
            strokeWidth="1.65"
            strokeLinejoin="round"
          />
        </svg>
      </div>

      {/* Zoom reset pill when pinched */}
      {zoom.scale > 1.05 && (
        <button
          type="button"
          data-touch-ui=""
          aria-label={t("desktop.touchResetZoom")}
          onClick={() => onZoomChange({ scale: 1, tx: 0, ty: 0 })}
          className="absolute top-3 right-3 z-30 inline-flex h-8 cursor-pointer items-center gap-1 rounded-full border border-white/20 bg-zinc-900/75 px-2.5 font-mono text-xs text-zinc-100 shadow-lg backdrop-blur-md active:scale-95"
        >
          <span>{zoom.scale.toFixed(1)}×</span>
          <span aria-hidden="true">↺</span>
        </button>
      )}

      {/* TailRemote frosted-glass curved bottom Mouse Dock */}
      <div
        ref={dockRef}
        data-touch-ui=""
        role="group"
        aria-label={t("desktop.touchMouseControls")}
        aria-hidden={dockHidden}
        className={cn(
          "rdev-mouse-dock",
          dockHidden && "dock-hidden",
          dockDragging && "dragging",
        )}
      >
        <button
          type="button"
          data-mouse-btn="0"
          aria-label={t("desktop.touchLeftClick")}
          className={cn("rdev-mouse-key rdev-mouse-left", heldMouseBtn === 0 && "held")}
          onPointerDown={(e) => onMouseKeyDown(0, e)}
          onPointerMove={onMouseKeyMove}
          onPointerUp={onMouseKeyRelease}
          onPointerCancel={onMouseKeyRelease}
          onLostPointerCapture={onMouseKeyRelease}
        >
          <svg className="rdev-mouse-key-art" viewBox="0 0 62 70" width="62" height="70" aria-hidden="true">
            <path
              className="rdev-key-shape"
              d="M.5 56A80.5 55.5 0 0 1 40.99 7.84A15 15 0 0 1 61.5 21.79V60.5A9 9 0 0 1 52.5 69.5H14A13.5 13.5 0 0 1 .5 56Z"
            />
          </svg>
        </button>

        <div
          ref={wheelRef}
          role="slider"
          tabIndex={0}
          aria-label={t("desktop.touchScrollWheel")}
          aria-orientation="vertical"
          aria-valuenow={0}
          className={cn(
            "rdev-mouse-wheel",
            wheelState === "held" && "held",
            wheelState === "scrolling" && "scrolling",
          )}
          onPointerDown={onWheelDown}
          onPointerMove={onWheelMove}
          onPointerUp={(e) => endWheel(e, true)}
          onPointerCancel={(e) => endWheel(e, false)}
          onLostPointerCapture={(e) => endWheel(e, false)}
        >
          <span className="rdev-wheel-ridges" aria-hidden="true" />
        </div>

        <button
          type="button"
          data-mouse-btn="2"
          aria-label={t("desktop.touchRightClick")}
          className={cn("rdev-mouse-key rdev-mouse-right", heldMouseBtn === 2 && "held")}
          onPointerDown={(e) => onMouseKeyDown(2, e)}
          onPointerMove={onMouseKeyMove}
          onPointerUp={onMouseKeyRelease}
          onPointerCancel={onMouseKeyRelease}
          onLostPointerCapture={onMouseKeyRelease}
        >
          <svg className="rdev-mouse-key-art" viewBox="0 0 62 70" width="62" height="70" aria-hidden="true">
            <path
              className="rdev-key-shape"
              d="M.5 56A80.5 55.5 0 0 1 40.99 7.84A15 15 0 0 1 61.5 21.79V60.5A9 9 0 0 1 52.5 69.5H14A13.5 13.5 0 0 1 .5 56Z"
            />
          </svg>
        </button>
      </div>

      {/* Floating Soft Keyboard Toggle */}
      <button
        type="button"
        data-touch-ui=""
        aria-label={t("desktop.touchKeyboard")}
        aria-pressed={kbOpen}
        aria-hidden={kbOpen}
        onClick={(e) => {
          e.stopPropagation();
          toggleSoftKeyboard();
        }}
        className={cn(
          "rdev-dock-keyboard",
          kbSolo && "dock-solo",
          (kbOpen || dockDragging) && "dock-hidden",
        )}
      >
        <svg
          className="size-5"
          viewBox="0 0 16 16"
          fill="none"
          stroke="currentColor"
          strokeWidth="1.5"
          strokeLinecap="round"
          strokeLinejoin="round"
          aria-hidden="true"
        >
          <rect x="1.5" y="3.5" width="13" height="9" rx="1.5" />
          <path d="M4.25 6.5h.5M7 6.5h.5M9.75 6.5h.5M11.75 6.5h.5M5 9.5h6" />
        </svg>
      </button>

      {/* Hidden textarea to summon native mobile IME / soft keyboard */}
      <textarea
        ref={softKbRef}
        data-touch-ui=""
        aria-label={t("desktop.touchKeyboard")}
        rows={1}
        autoComplete="off"
        autoCapitalize="off"
        spellCheck={false}
        className="rdev-soft-keyboard"
      />

      {/* Two-row TailRemote Special Key Bar above virtual keyboard */}
      {kbOpen && (
        <div
          ref={keyBarRef}
          data-touch-ui=""
          role="toolbar"
          aria-label={t("desktop.touchSpecialKeys")}
          style={{ ["--kb-offset" as string]: `${kbOffset}px` }}
          className="rdev-key-bar"
        >
          <div className="rdev-key-bar-row">
            <button
              type="button"
              onPointerDown={(e) => e.preventDefault()}
              onMouseDown={(e) => e.preventDefault()}
              onClick={() => tapKey("Escape")}
            >
              Esc
            </button>
            <button
              type="button"
              onPointerDown={(e) => e.preventDefault()}
              onMouseDown={(e) => e.preventDefault()}
              onClick={() => tapKey("Tab")}
            >
              Tab
            </button>
            <div className="rdev-key-bar-arrows">
              {(
                [
                  ["ArrowUp", "▲\uFE0E"],
                  ["ArrowDown", "▼\uFE0E"],
                  ["ArrowLeft", "◀\uFE0E"],
                  ["ArrowRight", "▶\uFE0E"],
                ] as const
              ).map(([code, label]) => (
                <button
                  key={code}
                  type="button"
                  onPointerDown={(e) => e.preventDefault()}
                  onMouseDown={(e) => e.preventDefault()}
                  onClick={() => tapKey(code)}
                >
                  {label}
                </button>
              ))}
            </div>
            <button
              type="button"
              onPointerDown={(e) => e.preventDefault()}
              onMouseDown={(e) => e.preventDefault()}
              onClick={() => tapKey("Delete")}
            >
              Del
            </button>
          </div>

          <div className="rdev-key-bar-row">
            {keyBarConfig.mods.map(([code, label]) => (
              <button
                key={code}
                type="button"
                aria-pressed={latchedList.includes(code)}
                onPointerDown={(e) => e.preventDefault()}
                onMouseDown={(e) => e.preventDefault()}
                onClick={() => toggleModifier(code)}
              >
                {label}
              </button>
            ))}
            {keyBarConfig.combos.map(([modCode, keyCode, label]) => (
              <button
                key={label}
                type="button"
                onPointerDown={(e) => e.preventDefault()}
                onMouseDown={(e) => e.preventDefault()}
                onClick={() => tapCombo(modCode, keyCode)}
              >
                {label}
              </button>
            ))}
            <button
              type="button"
              className="rdev-key-bar-hide"
              aria-label={t("desktop.touchHideKeyboard")}
              onPointerDown={(e) => e.preventDefault()}
              onMouseDown={(e) => e.preventDefault()}
              onClick={() => softKbRef.current?.blur()}
            >
              ⌄
            </button>
          </div>
        </div>
      )}
    </>
  );
}
