type KeyboardLock = {
  lock(keys?: string[]): Promise<void>;
  unlock(): void;
};

// Keyboard Lock is optional, secure-context/permission gated, and effective for
// reserved shortcuts only in supported fullscreen browsers. Never claim that
// it can intercept OS-reserved combinations (e.g. Windows Alt+Tab).
// Keep Escape browser-owned so a user can always exit remote capture.
const remoteKeys = [
  "AltLeft", "AltRight", "ControlLeft", "ControlRight",
  "ShiftLeft", "ShiftRight", "MetaLeft", "MetaRight",
  "Tab", "ContextMenu", "F1", "F2", "F3", "F4", "F5", "F6",
  "F7", "F8", "F9", "F10", "F11", "F12",
  ..."ABCDEFGHIJKLMNOPQRSTUVWXYZ".split("").map(key => `Key${key}`),
  ..."0123456789".split("").map(key => `Digit${key}`),
];

/** One lease per viewer; an old async completion must not unlock a new owner. */
const owners = new WeakMap<Document, object>();

export function attachDesktopKeyboardLock(target: HTMLElement, allowed: () => boolean): () => void {
  const doc = target.ownerDocument;
  const win = doc.defaultView;
  const keyboard = (win?.navigator as Navigator & { keyboard?: KeyboardLock } | undefined)?.keyboard;
  if (!keyboard?.lock || !keyboard.unlock) return () => {};
  const owner = {};
  let generation = 0;
  let requested = false;
  let disposed = false;
  const eligible = () => !disposed && target.isConnected && !doc.hidden && doc.hasFocus() &&
    doc.activeElement === target && allowed() && !!doc.fullscreenElement?.contains(target);
  const release = () => {
    generation++;
    requested = false;
    if (owners.get(doc) !== owner) return;
    owners.delete(doc);
    keyboard.unlock();
  };
  const sync = () => {
    if (!eligible()) { release(); return; }
    if (requested && owners.get(doc) === owner) return;
    requested = true;
    owners.set(doc, owner);
    const token = ++generation;
    try {
      Promise.resolve(keyboard.lock([...remoteKeys])).then(() => {
        if (owners.get(doc) !== owner || token !== generation) return;
        if (!eligible()) release();
      }, () => {
        if (token === generation) release();
      });
    } catch {
      release(); // Unsupported or policy denied: normal event handling remains.
    }
  };
  const events = ["fullscreenchange", "visibilitychange", "focusin", "focusout"];
  for (const event of events) doc.addEventListener(event, sync);
  win?.addEventListener("blur", release);
  win?.addEventListener("focus", sync);
  target.addEventListener("pointerdown", sync);
  sync();
  return () => {
    disposed = true;
    for (const event of events) doc.removeEventListener(event, sync);
    win?.removeEventListener("blur", release);
    win?.removeEventListener("focus", sync);
    target.removeEventListener("pointerdown", sync);
    release();
  };
}
