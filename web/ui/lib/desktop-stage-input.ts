import { desktopOwnsKeyboard } from "./desktop-input-focus";
import { attachDesktopKeyboardLock } from "./desktop-keyboard-lock";
import type { DesktopCanvasInput } from "./desktop-input";

/* GPU desktop input wiring shared by the standalone desktop page and the agent
 * desktop panel. Both attach the same native listeners to a stage whose
 * elements unmount with the connection mode, so the callers re-run the wiring
 * on every re-attach while the listeners themselves stay identical. */

/** The GPU input surface: the overlay covering the video/canvas. */
type DesktopGpuInputApi = {
  gpuInputAllowed: () => boolean;
  gpuPointerTypes: () => string[];
  gpuSend: (message: unknown) => void;
  gpuPointerMessage: (
    event: PointerEvent,
    eventType: string,
    point?: { x: number; y: number },
  ) => unknown;
  gpuKeyMessage: (
    event: KeyboardEvent,
    eventType: string,
  ) => { KeyboardEvent: Record<string, unknown> };
  gpuTextInput: (text: string | null) => void;
  gpuReleaseKeyboard: () => void;
};

/** Window-level capture needs the same calls plus the session lifecycle. */
type DesktopCaptureApi = DesktopGpuInputApi & {
  desktopReleaseKeyboard: () => void;
  pollClipboardSync: () => void;
};

type TextComposition = {
  composing: { current: boolean };
  ignoreNextTextInput: { current: boolean };
};

/** True while the target is a real form field: typing belongs to the page. */
function isFormField(target: EventTarget | null) {
  return (
    target instanceof HTMLInputElement ||
    target instanceof HTMLTextAreaElement ||
    target instanceof HTMLSelectElement
  );
}

/** Attach the legacy canvas input plus all GPU overlay listeners. The caller
 * owns `mode` because a folded panel also gates input on visibility. */
export function attachDesktopStageInput({
  canvas,
  overlay,
  input,
  api,
  composing,
  ignoreNextTextInput,
  heldKeys,
  socket,
  mode,
  pointerLock,
  globalMouse,
  ignoreTouchPointers,
  mouseEnabled,
  socketOpen,
  fail,
}: TextComposition & {
  canvas: HTMLCanvasElement | null;
  overlay: HTMLElement | null;
  input: DesktopCanvasInput;
  api: () => DesktopGpuInputApi;
  heldKeys: { current: Map<string, Record<string, unknown>> };
  socket: () => WebSocket | null;
  mode: () => "control" | "cursor" | null;
  pointerLock?: () => boolean;
  globalMouse?: () => boolean;
  ignoreTouchPointers?: () => boolean;
  mouseEnabled: () => boolean;
  socketOpen: () => boolean;
  fail: (cause: unknown) => void;
}): () => void {
  const cleanups: (() => void)[] = [];
  const on = <E extends Event>(
    el: HTMLElement,
    type: string,
    fn: (e: E) => void,
    opts?: AddEventListenerOptions,
  ) => {
    // The listener is registered for one specific event type, so the
    // caller's narrower event type is sound at runtime.
    const listener = fn as EventListener;
    el.addEventListener(type, listener, opts);
    cleanups.push(() => el.removeEventListener(type, listener, opts));
  };

  if (canvas) {
    cleanups.push(
      input.attach(canvas, { socket, mode, error: fail, globalKeyboard: true, pointerLock, globalMouse, ignoreTouchPointers }),
    );
  }

  if (overlay) {
    cleanups.push(attachDesktopKeyboardLock(overlay, () => api().gpuInputAllowed() && desktopOwnsKeyboard(overlay)));
    on(overlay, "contextmenu", (e: Event) => e.preventDefault());
    on(overlay, "auxclick", (e: Event) => e.preventDefault());
    // Pointer lock freezes client coordinates, so a locked GPU session
    // accumulates relative movement into a virtual normalized position and
    // sends that instead of the frozen pointer location.
    const doc = overlay.ownerDocument;
    let locked = false;
    let virtualX = 0.5;
    let virtualY = 0.5;
    const lockedPoint = { x: 0.5, y: 0.5 };
    const pressedAt = new Map<string, PointerEvent>();
    const pressedKey = (ev: PointerEvent) => `${ev.pointerId ?? 0}:${ev.button}`;
    const releasePressedButtons = (point?: { x: number; y: number }, pointerId?: number) => {
      if (!pressedAt.size) return;
      const current = api();
      for (const [key, event] of Array.from(pressedAt.entries())) {
        if (pointerId !== undefined && event.pointerId !== pointerId) continue;
        const msg = current.gpuPointerMessage(event, "pointerup", point) as {
          PointerEvent?: { buttons?: number };
        };
        if (msg?.PointerEvent) msg.PointerEvent.buttons = 0;
        current.gpuSend(msg);
        pressedAt.delete(key);
      }
    };
    const onLockChange = () => {
      const next = doc.pointerLockElement === overlay;
      if (next === locked) return;
      locked = next;
      if (locked) {
        virtualX = 0.5;
        virtualY = 0.5;
        lockedPoint.x = virtualX;
        lockedPoint.y = virtualY;
        return;
      }
      // Esc unlocks with buttons still down; release them so the remote does
      // not stay stuck in a drag.
      releasePressedButtons({ x: virtualX, y: virtualY });
    };
    doc.addEventListener("pointerlockchange", onLockChange);
    cleanups.push(() => doc.removeEventListener("pointerlockchange", onLockChange));
    const trackLockedMove = (ev: PointerEvent) => {
      const rect = overlay.getBoundingClientRect();
      virtualX = Math.max(0, Math.min(1, virtualX + (ev.movementX || 0) / Math.max(1, rect.width)));
      virtualY = Math.max(0, Math.min(1, virtualY + (ev.movementY || 0) / Math.max(1, rect.height)));
      lockedPoint.x = virtualX;
      lockedPoint.y = virtualY;
      return lockedPoint;
    };
    const gpuModCodes: Record<"ctrlKey" | "altKey" | "shiftKey" | "metaKey", ReadonlySet<string>> = {
      ctrlKey: new Set(["ControlLeft", "ControlRight", "Control"]),
      altKey: new Set(["AltLeft", "AltRight", "Alt", "AltGraph"]),
      shiftKey: new Set(["ShiftLeft", "ShiftRight", "Shift"]),
      metaKey: new Set(["MetaLeft", "MetaRight", "Meta", "OSLeft", "OSRight"]),
    };
    const gpuModFlags = ["ctrlKey", "altKey", "shiftKey", "metaKey"] as const;
    const isGpuModifier = (held: Record<string, unknown>) => {
      const code = String(held.code || held.key || "");
      return gpuModFlags.some((flag) => gpuModCodes[flag].has(code));
    };
    const releaseGpuMetaChords = (current: DesktopGpuInputApi) => {
      for (const [id, held] of Array.from(heldKeys.current.entries())) {
        if (isGpuModifier(held) || held.meta !== true) continue;
        current.gpuSend({
          KeyboardEvent: { ...held, event_type: "up", ctrl: false, alt: false, shift: false, meta: false },
        });
        heldKeys.current.delete(id);
      }
    };
    const reconcileGpuModifiers = (
      current: DesktopGpuInputApi,
      e: KeyboardEvent | MouseEvent,
      ignoreIdentity?: string,
    ) => {
      if (!heldKeys.current.size) return;
      let metaReleased = false;
      for (const flag of gpuModFlags) {
        if (e[flag]) continue;
        for (const [id, held] of Array.from(heldKeys.current.entries())) {
          if (id === ignoreIdentity) continue;
          const code = String(held.code || held.key || "");
          if (!gpuModCodes[flag].has(code)) continue;
          current.gpuSend({
            KeyboardEvent: {
              ...held,
              event_type: "up",
              ctrl: e.ctrlKey,
              alt: e.altKey,
              shift: e.shiftKey,
              meta: e.metaKey,
            },
          });
          heldKeys.current.delete(id);
          if (flag === "metaKey") metaReleased = true;
        }
      }
      if (metaReleased) {
        const stillMeta = Array.from(heldKeys.current.values()).some((held) =>
          gpuModCodes.metaKey.has(String(held.code || held.key || "")),
        );
        if (!stillMeta) releaseGpuMetaChords(current);
      }
    };
    for (const type of [
      "pointerdown",
      "pointermove",
      "pointerup",
      "pointercancel",
      "pointerover",
      "pointerenter",
      "pointerleave",
      "pointerout",
    ]) {
      on(overlay, type, (e: PointerEvent) => {
        if (e.pointerType === "touch" && ignoreTouchPointers?.()) return;
        const current = api();
        if (!current.gpuInputAllowed()) return;
        if (!current.gpuPointerTypes().includes(e.pointerType || "mouse")) return;
        if (type === "pointerdown") overlay.focus({ preventScroll: true });
        if (type === "pointerdown" || type === "pointermove" || type === "pointerup") {
          reconcileGpuModifiers(current, e);
        }
        const coalesced =
          type === "pointermove" && typeof e.getCoalescedEvents === "function"
            ? e.getCoalescedEvents()
            : null;
        const events = coalesced && coalesced.length > 0 ? coalesced : [e];
        for (const ev of events) {
          const point = locked && type === "pointermove" ? trackLockedMove(ev) : undefined;
          current.gpuSend(current.gpuPointerMessage(ev, type, locked ? point ?? lockedPoint : undefined));
          if (type === "pointerdown") pressedAt.set(pressedKey(ev), ev);
          else if (type === "pointerup") pressedAt.delete(pressedKey(ev));
          else if (type === "pointercancel") {
            for (const [key, held] of Array.from(pressedAt.entries())) {
              if (held.pointerId === ev.pointerId) pressedAt.delete(key);
            }
          }
        }
        // Request the lock after forwarding the press so this click still
        // reaches the remote at its absolute position. Touch and pen pointers
        // never engage pointer lock (it breaks multi-touch and absolute ink).
        const canLockPointer = e.pointerType !== "touch" && e.pointerType !== "pen";
        if (type === "pointerdown" && !locked) {
          if (canLockPointer && pointerLock?.() && typeof overlay.requestPointerLock === "function") {
            try {
              const request = overlay.requestPointerLock();
              if (request && typeof (request as Promise<void>).catch === "function")
                (request as Promise<void>).catch(() => {});
            } catch {
              /* pointer lock is optional */
            }
          } else if (overlay.setPointerCapture) {
            try {
              overlay.setPointerCapture(e.pointerId);
            } catch {
              /* pointer capture is optional */
            }
          }
        } else if (
          (type === "pointerup" || type === "pointercancel") &&
          !locked &&
          overlay.hasPointerCapture?.(e.pointerId)
        ) {
          try {
            overlay.releasePointerCapture(e.pointerId);
          } catch {
            /* ignore if capture already ended */
          }
        }
        e.preventDefault();
        e.stopPropagation();
      });
    }
    on(overlay, "lostpointercapture", (e: PointerEvent) => {
      if (!locked) releasePressedButtons(undefined, typeof e.pointerId === "number" ? e.pointerId : undefined);
    });
    on(
      overlay,
      "wheel",
      (e: WheelEvent) => {
        const current = api();
        if (!current.gpuInputAllowed() || !mouseEnabled()) return;
        reconcileGpuModifiers(current, e);
        let scale = 1;
        if (e.deltaMode === 1) scale = 10;
        else if (e.deltaMode === 2) scale = 1000;
        current.gpuSend({
          WheelEvent: {
            dx: Math.round(scale * e.deltaX),
            dy: -Math.round(scale * e.deltaY),
            timestamp: Math.round(e.timeStamp * 1000),
          },
        });
        e.preventDefault();
        e.stopPropagation();
      },
      { passive: false },
    );
    on(overlay, "blur", () => {
      api().gpuReleaseKeyboard();
      composing.current = false;
      ignoreNextTextInput.current = false;
    });
    on(overlay, "keydown", (e: KeyboardEvent) => {
      const current = api();
      if (!current.gpuInputAllowed() || !socketOpen()) return;
      if (composing.current || e.isComposing || e.key === "Process" || e.keyCode === 229) {
        e.preventDefault();
        e.stopPropagation();
        return;
      }
      const identity = `${e.code || e.key}:${e.location}`;
      reconcileGpuModifiers(current, e, identity);
      const eventType = e.repeat && heldKeys.current.has(identity) ? "repeat" : "down";
      const msg = current.gpuKeyMessage(e, eventType);
      current.gpuSend(msg);
      if (eventType === "down") heldKeys.current.set(identity, msg.KeyboardEvent);
      e.preventDefault();
      e.stopPropagation();
    });
    on(overlay, "keyup", (e: KeyboardEvent) => {
      const identity = `${e.code || e.key}:${e.location}`;
      if (!heldKeys.current.has(identity)) return;
      const current = api();
      reconcileGpuModifiers(current, e, identity);
      const msg = current.gpuKeyMessage(e, "up");
      current.gpuSend(msg);
      heldKeys.current.delete(identity);
      if (gpuModCodes.metaKey.has(e.code || e.key)) {
        const stillMeta = Array.from(heldKeys.current.values()).some((held) =>
          gpuModCodes.metaKey.has(String(held.code || held.key || "")),
        );
        if (!stillMeta) releaseGpuMetaChords(current);
      }
      e.preventDefault();
      e.stopPropagation();
    });
  }

  return () => {
    for (const fn of cleanups) fn();
  };
}

/** Capture keystrokes/text aimed at the remote desktop instead of the page:
 * focus/blur, tab visibility and IME-aware text entry. */
export function attachDesktopCaptureListeners({
  overlay,
  api,
  composing,
  ignoreNextTextInput,
  streaming,
  resumeVideo,
}: TextComposition & {
  overlay: { current: HTMLElement | null };
  api: () => DesktopCaptureApi;
  /** True while a GPU stream owns the connection. */
  streaming: () => boolean;
  /** Whether a returning tab should resume video playback. */
  resumeVideo: () => boolean;
}): () => void {
  const on = <E extends Event>(
    el: Window | Document,
    type: string,
    fn: (e: E) => void,
    opts?: AddEventListenerOptions | boolean,
  ) => {
    // The listener is registered for one specific event type, so the
    // caller's narrower event type is sound at runtime.
    const listener = fn as EventListener;
    el.addEventListener(type, listener, opts);
    return () => el.removeEventListener(type, listener, opts);
  };
  const textTarget = () => {
    const current = api();
    if (!current.gpuInputAllowed() || !desktopOwnsKeyboard(overlay.current)) return null;
    return current;
  };
  const cleanups = [
    on(window, "focus", () => api().pollClipboardSync(), true),
    on(window, "blur", () => {
      const current = api();
      current.desktopReleaseKeyboard();
      current.gpuReleaseKeyboard();
    }),
    on(
      document,
      "visibilitychange",
      () => {
        const current = api();
        if (document.hidden) {
          current.gpuReleaseKeyboard();
          current.desktopReleaseKeyboard();
          if (streaming()) current.gpuSend("PauseVideo");
          return;
        }
        current.pollClipboardSync();
        if (streaming() && resumeVideo()) current.gpuSend("ResumeVideo");
      },
      true,
    ),
    on(
      window,
      "beforeinput",
      (e: InputEvent) => {
        const current = textTarget();
        if (!current || isFormField(e.target)) return;
        if (
          e.inputType === "insertCompositionText" ||
          (e.inputType === "insertText" && ignoreNextTextInput.current)
        ) {
          ignoreNextTextInput.current = false;
          e.preventDefault();
          e.stopPropagation();
          return;
        }
        if (e.inputType !== "insertText" && e.inputType !== "insertLineBreak") return;
        current.gpuTextInput(e.inputType === "insertLineBreak" ? "\n" : e.data);
        e.preventDefault();
        e.stopPropagation();
      },
      true,
    ),
    on(
      window,
      "paste",
      (e: ClipboardEvent) => {
        const current = textTarget();
        if (!current || isFormField(e.target)) return;
        current.gpuTextInput(e.clipboardData?.getData("text") || "");
        e.preventDefault();
        e.stopPropagation();
      },
      true,
    ),
    on(
      window,
      "compositionstart",
      (e: CompositionEvent) => {
        if (!textTarget()) return;
        composing.current = true;
        e.preventDefault();
        e.stopPropagation();
      },
      true,
    ),
    on(
      window,
      "compositionend",
      (e: CompositionEvent) => {
        const current = textTarget();
        if (!current) return;
        composing.current = false;
        ignoreNextTextInput.current = true;
        current.gpuTextInput(e.data || "");
        setTimeout(() => {
          ignoreNextTextInput.current = false;
        }, 0);
        e.preventDefault();
        e.stopPropagation();
      },
      true,
    ),
  ];
  return () => {
    for (const fn of cleanups) fn();
  };
}
