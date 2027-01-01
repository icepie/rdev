import type { IDisposable } from "@xterm/xterm";

/**
 * Zero-width space sentinel kept in Restty's hidden IME textarea when idle so
 * Android/iOS virtual keyboards always have a character before the caret to
 * delete when the user presses Backspace.
 */
export const RESTTY_IME_SENTINEL = "\u200B";

const COMMIT_DEDUPE_MS = 80;
const CONTROL_DEDUPE_MS = 60;
const TAP_MAX_MOVE_PX = 10;

export interface ResttyImePatchEnv {
  userAgent?: string;
  coarsePointer?: boolean;
  anyCoarsePointer?: boolean;
  maxTouchPoints?: number;
}

/**
 * Detects touch / mobile / tablet environments (including Android tablets in
 * "Desktop site" mode where UA mimics Linux/macOS but touch pointers exist).
 */
export function shouldPatchResttyIme(env?: ResttyImePatchEnv): boolean {
  if (env) {
    const ua = env.userAgent ?? "";
    if (/Android|iPhone|iPad|iPod|HarmonyOS|Mobile|Tablet/i.test(ua)) {
      return true;
    }
    if (env.coarsePointer) return true;
    return Boolean(env.anyCoarsePointer && (env.maxTouchPoints ?? 0) > 0);
  }
  if (typeof window === "undefined" || typeof navigator === "undefined") {
    return false;
  }
  const ua = navigator.userAgent || "";
  if (/Android|iPhone|iPad|iPod|HarmonyOS|Mobile|Tablet/i.test(ua)) {
    return true;
  }
  if (window.matchMedia?.("(pointer: coarse)").matches) {
    return true;
  }
  return Boolean(
    window.matchMedia?.("(any-pointer: coarse)").matches &&
      (navigator.maxTouchPoints ?? 0) > 0,
  );
}

export interface ResttyMobileImePatchOptions {
  canvas: HTMLCanvasElement;
  imeInput: HTMLTextAreaElement;
  sendData: (data: string) => void;
  clearSelection?: () => void;
  now?: () => number;
}

function stripSentinel(text: string): string {
  return text.replace(/\u200B/g, "");
}

function isBackwardDeleteType(inputType: string): boolean {
  return (
    inputType === "deleteContentBackward" ||
    inputType === "deleteWordBackward" ||
    inputType === "deleteSoftLineBackward" ||
    inputType === "deleteHardLineBackward" ||
    inputType === "deleteEntireSoftLine"
  );
}

function isLineBreakType(inputType: string): boolean {
  return inputType === "insertLineBreak" || inputType === "insertParagraph";
}

/**
 * Runtime IME compatibility patch for Restty (`0.3.2`) on Android / iOS /
 * tablet touch keyboards.
 *
 * Fixes 3 upstream Restty issues without modifying `node_modules`:
 * 1. Sticky `suppressNextInput` flag after `compositionend` swallowing the next
 *    keystroke on Android Chrome / Gboard / Sogou / WeChat IMEs.
 * 2. Empty hidden `<textarea>` breaking Backspace on Android soft keyboards
 *    (fixed via a zero-width space sentinel).
 * 3. Missing synchronous tap-to-focus on `imeInput` preventing the Android /
 *    iPadOS soft keyboard from appearing reliably.
 */
export function installResttyMobileImePatch(
  options: ResttyMobileImePatchOptions,
): IDisposable {
  const { canvas, imeInput, sendData, clearSelection } = options;
  const now = options.now ?? (() => performance.now());

  // Make the hidden textarea reliably focusable by mobile/tablet browsers
  // without triggering viewport auto-zoom (font-size >= 16px).
  imeInput.tabIndex = 0;
  imeInput.autocapitalize = "off";
  imeInput.autocomplete = "off";
  imeInput.setAttribute("autocorrect", "off");
  imeInput.spellcheck = false;
  imeInput.setAttribute("enterkeyhint", "send");
  imeInput.setAttribute("inputmode", "text");
  imeInput.setAttribute("aria-label", "Terminal input");
  imeInput.style.fontSize = "16px";
  imeInput.style.opacity = "0.001";

  let disposed = false;
  let composing = false;
  let lastCommittedText = "";
  let lastCommittedAt = -Infinity;
  let lastBackspaceAt = -Infinity;
  let lastEnterAt = -Infinity;

  const resetSentinel = () => {
    if (disposed || composing) return;
    if (imeInput.value !== RESTTY_IME_SENTINEL) {
      imeInput.value = RESTTY_IME_SENTINEL;
    }
    try {
      imeInput.setSelectionRange(RESTTY_IME_SENTINEL.length, RESTTY_IME_SENTINEL.length);
    } catch {
      /* setSelectionRange unsupported in some environments */
    }
  };

  const focusIme = () => {
    if (disposed) return;
    resetSentinel();
    try {
      imeInput.focus({ preventScroll: true });
    } catch {
      imeInput.focus();
    }
    resetSentinel();
  };

  const emitBackspace = () => {
    const t = now();
    if (t - lastBackspaceAt <= CONTROL_DEDUPE_MS) return;
    lastBackspaceAt = t;
    clearSelection?.();
    sendData("\x7f");
  };

  const emitEnter = () => {
    const t = now();
    if (t - lastEnterAt <= CONTROL_DEDUPE_MS) return;
    lastEnterAt = t;
    clearSelection?.();
    sendData("\r");
  };

  const emitText = (raw: string, recordCommit = false) => {
    const text = stripSentinel(raw);
    if (!text) return;
    if (recordCommit) {
      lastCommittedText = text;
      lastCommittedAt = now();
    }
    clearSelection?.();
    sendData(text);
  };

  resetSentinel();

  // --- Synchronous tap-to-focus on canvas for reliable soft keyboard popup ---
  let touchStartX = 0;
  let touchStartY = 0;
  let touchMoved = false;

  const onTouchStart = (e: TouchEvent) => {
    if (e.touches.length !== 1) {
      touchMoved = true;
      return;
    }
    touchStartX = e.touches[0].clientX;
    touchStartY = e.touches[0].clientY;
    touchMoved = false;
  };

  const onTouchMove = (e: TouchEvent) => {
    if (touchMoved || e.touches.length !== 1) return;
    const dx = e.touches[0].clientX - touchStartX;
    const dy = e.touches[0].clientY - touchStartY;
    if (dx * dx + dy * dy > TAP_MAX_MOVE_PX * TAP_MAX_MOVE_PX) {
      touchMoved = true;
    }
  };

  const onTouchEnd = () => {
    if (!touchMoved) {
      focusIme();
    }
  };

  const onCanvasClick = () => {
    focusIme();
  };

  // --- Capture-phase IME pipeline on imeInput (preempts Restty's buggy handlers) ---
  const onCompositionStart = (e: CompositionEvent) => {
    e.stopImmediatePropagation();
    composing = true;
  };

  const onCompositionUpdate = (e: CompositionEvent) => {
    e.stopImmediatePropagation();
  };

  const onCompositionEnd = (e: CompositionEvent) => {
    e.stopImmediatePropagation();
    composing = false;
    const committed =
      typeof e.data === "string" && stripSentinel(e.data).length > 0
        ? e.data
        : imeInput.value;
    emitText(committed, true);
    queueMicrotask(() => {
      if (!disposed && !composing) {
        resetSentinel();
      }
    });
  };

  const onBeforeInput = (e: InputEvent) => {
    e.stopImmediatePropagation();
    if (composing || e.isComposing) return;

    const inputType = e.inputType || "";
    if (inputType === "insertFromPaste") {
      if (e.cancelable) e.preventDefault();
      const pasteText = e.dataTransfer?.getData("text/plain") || e.data || "";
      emitText(pasteText, true);
      resetSentinel();
      return;
    }
    if (isLineBreakType(inputType)) {
      if (e.cancelable) e.preventDefault();
      emitEnter();
      resetSentinel();
      return;
    }
    if (isBackwardDeleteType(inputType)) {
      if (e.cancelable) {
        e.preventDefault();
        emitBackspace();
        resetSentinel();
      }
      return;
    }
    // For insertText / insertReplacementText, let the browser update imeInput
    // and let onInput read the exact committed delta without breaking
    // non-cancelable Android beforeinput events.
  };

  const onInput = (e: Event) => {
    e.stopImmediatePropagation();
    const inputEv = e as InputEvent;
    if (composing || inputEv.isComposing) return;

    const inputType = inputEv.inputType || "";
    if (isLineBreakType(inputType)) {
      emitEnter();
      resetSentinel();
      return;
    }
    if (isBackwardDeleteType(inputType) || imeInput.value === "") {
      emitBackspace();
      resetSentinel();
      return;
    }

    const fromValue = stripSentinel(imeInput.value);
    const fromData =
      typeof inputEv.data === "string" ? stripSentinel(inputEv.data) : "";
    const text = fromValue || fromData;
    resetSentinel();

    if (!text) return;
    if (text === lastCommittedText && now() - lastCommittedAt <= COMMIT_DEDUPE_MS) {
      lastCommittedText = "";
      return;
    }
    if (text === "\n" || text === "\r") {
      emitEnter();
      return;
    }
    emitText(text, false);
  };

  const onPaste = (e: ClipboardEvent) => {
    e.preventDefault();
    e.stopImmediatePropagation();
    const text = e.clipboardData?.getData("text/plain") || "";
    emitText(text, true);
    resetSentinel();
  };

  const onKeyDown = (e: KeyboardEvent) => {
    // Android virtual keyboards commonly emit key="Unidentified" / keyCode=229
    // before firing beforeinput/input/composition events. Never let Restty's
    // window keydown handler touch these.
    if (e.key === "Unidentified" || e.keyCode === 229 || e.isComposing || composing) {
      e.stopPropagation();
      return;
    }
    if (!e.ctrlKey && !e.metaKey && !e.altKey) {
      if (e.key === "Backspace") {
        e.preventDefault();
        e.stopPropagation();
        emitBackspace();
        resetSentinel();
        return;
      }
      if (e.key === "Enter") {
        e.preventDefault();
        e.stopPropagation();
        emitEnter();
        resetSentinel();
        return;
      }
    }
  };

  const onFocus = () => {
    if (!composing && imeInput.value === "") {
      resetSentinel();
    }
  };

  canvas.addEventListener("touchstart", onTouchStart, { passive: true });
  canvas.addEventListener("touchmove", onTouchMove, { passive: true });
  canvas.addEventListener("touchend", onTouchEnd, { passive: true });
  canvas.addEventListener("click", onCanvasClick);

  imeInput.addEventListener("compositionstart", onCompositionStart, true);
  imeInput.addEventListener("compositionupdate", onCompositionUpdate, true);
  imeInput.addEventListener("compositionend", onCompositionEnd, true);
  imeInput.addEventListener("beforeinput", onBeforeInput, true);
  imeInput.addEventListener("input", onInput, true);
  imeInput.addEventListener("paste", onPaste, true);
  imeInput.addEventListener("keydown", onKeyDown, true);
  imeInput.addEventListener("focus", onFocus);

  return {
    dispose() {
      if (disposed) return;
      disposed = true;
      canvas.removeEventListener("touchstart", onTouchStart);
      canvas.removeEventListener("touchmove", onTouchMove);
      canvas.removeEventListener("touchend", onTouchEnd);
      canvas.removeEventListener("click", onCanvasClick);

      imeInput.removeEventListener("compositionstart", onCompositionStart, true);
      imeInput.removeEventListener("compositionupdate", onCompositionUpdate, true);
      imeInput.removeEventListener("compositionend", onCompositionEnd, true);
      imeInput.removeEventListener("beforeinput", onBeforeInput, true);
      imeInput.removeEventListener("input", onInput, true);
      imeInput.removeEventListener("paste", onPaste, true);
      imeInput.removeEventListener("keydown", onKeyDown, true);
      imeInput.removeEventListener("focus", onFocus);
    },
  };
}
