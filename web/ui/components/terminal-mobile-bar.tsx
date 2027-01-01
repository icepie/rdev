import { useRef, useState } from "react";
import { Icon } from "./icon";
import { cn } from "../lib/utils";

export interface MobileTerminalModifiers {
  ctrl: boolean;
  alt: boolean;
}

/**
 * Applies sticky mobile Ctrl / Alt modifiers to a single terminal input payload.
 * Returns the transformed string and whether modifiers were consumed.
 */
export function applyMobileTerminalModifiers(
  data: string,
  mods: MobileTerminalModifiers,
): { out: string; consumed: boolean } {
  if (!data || (!mods.ctrl && !mods.alt)) {
    return { out: data, consumed: false };
  }
  let out = data;
  if (mods.ctrl && data.length === 1) {
    const code = data.charCodeAt(0);
    if (code >= 0x61 && code <= 0x7a) {
      // a-z -> 0x01..0x1a
      out = String.fromCharCode(code - 0x60);
    } else if (code >= 0x41 && code <= 0x5a) {
      // A-Z -> 0x01..0x1a
      out = String.fromCharCode(code - 0x40);
    } else if (code >= 0x5b && code <= 0x5f) {
      // [ \ ] ^ _ -> 0x1b..0x1f
      out = String.fromCharCode(code - 0x40);
    } else if (data === " " || data === "@") {
      out = "\x00";
    } else if (data === "?") {
      out = "\x7f";
    }
  }
  if (mods.alt && !out.startsWith("\x1b")) {
    out = `\x1b${out}`;
  }
  return { out, consumed: true };
}

interface MobileKeyDef {
  label: string;
  key: string;
  ariaLabel?: string;
}

const MOBILE_KEYS: MobileKeyDef[] = [
  { label: "Esc", key: "\u001b" },
  { label: "Tab", key: "\t" },
  { label: "Ctrl+C", key: "\u0003" },
  { label: "Ctrl+D", key: "\u0004" },
  { label: "Ctrl+L", key: "\u000c" },
  { label: "↑", key: "\u001b[A", ariaLabel: "Up" },
  { label: "↓", key: "\u001b[B", ariaLabel: "Down" },
  { label: "←", key: "\u001b[D", ariaLabel: "Left" },
  { label: "→", key: "\u001b[C", ariaLabel: "Right" },
  { label: "Home", key: "\u001b[H" },
  { label: "End", key: "\u001b[F" },
  { label: "PgUp", key: "\u001b[5~" },
  { label: "PgDn", key: "\u001b[6~" },
  { label: "/", key: "/" },
  { label: "-", key: "-" },
  { label: "|", key: "|" },
  { label: "~", key: "~" },
  { label: "Enter", key: "\r" },
];

export const TERMINAL_KEYBOARD_BAR_STORAGE_KEY = "rdevTerminal.keyboardBar";

/**
 * Returns whether the terminal accessory keyboard bar should be shown by
 * default: enabled on phones AND tablets (portrait or landscape) as well as
 * narrow mobile viewports, without requiring manual activation.
 */
export function detectTouchKeyboardDefault(
  env?: {
    coarsePointer?: boolean;
    anyCoarsePointer?: boolean;
    maxTouchPoints?: number;
    innerWidth?: number;
    narrowViewport?: boolean;
  },
): boolean {
  if (env) {
    if (env.coarsePointer) return true;
    if (env.anyCoarsePointer && (env.maxTouchPoints ?? 0) > 0 && (env.innerWidth ?? 0) <= 1440) {
      return true;
    }
    return Boolean(env.narrowViewport);
  }
  if (typeof window === "undefined" || typeof navigator === "undefined") return false;
  const coarsePointer = Boolean(window.matchMedia?.("(pointer: coarse)").matches);
  if (coarsePointer) return true;
  const anyCoarsePointer = Boolean(window.matchMedia?.("(any-pointer: coarse)").matches);
  const maxTouchPoints = navigator.maxTouchPoints ?? 0;
  if (anyCoarsePointer && maxTouchPoints > 0 && window.innerWidth <= 1440) return true;
  return Boolean(window.matchMedia?.("(max-width: 767px)").matches);
}

export function TerminalMobileBar({
  visible = true,
  modifiers,
  onToggleModifier,
  onSendData,
  onFocusTerminal,
  t,
}: {
  visible?: boolean;
  modifiers: MobileTerminalModifiers;
  onToggleModifier: (mod: "ctrl" | "alt") => void;
  onSendData: (data: string) => void;
  onFocusTerminal: () => void;
  t: (k: string, v?: Record<string, string | number>) => string;
}) {
  const [composerOpen, setComposerOpen] = useState(false);
  const [draft, setDraft] = useState("");
  const inputRef = useRef<HTMLInputElement>(null);

  const keepKeyboardFocus = (e: React.PointerEvent | React.MouseEvent) => {
    e.preventDefault();
  };

  const sendDraft = (appendEnter: boolean) => {
    if (!draft && !appendEnter) return;
    const payload = appendEnter ? `${draft}\r` : draft;
    onSendData(payload);
    setDraft("");
    inputRef.current?.focus();
  };

  const handlePaste = async () => {
    try {
      const text = await navigator.clipboard?.readText?.();
      if (text) {
        onSendData(text);
        onFocusTerminal();
        return;
      }
    } catch {
      /* Clipboard read may be blocked on HTTP or mobile WebViews */
    }
    setComposerOpen(true);
    setTimeout(() => inputRef.current?.focus(), 30);
  };

  if (!visible) return null;

  return (
    <div
      data-terminal-keyboard-bar="true"
      className="flex shrink-0 flex-col border-t border-border/70 bg-[var(--surface)]/95 pb-[var(--app-safe-area-bottom,0px)] backdrop-blur-sm"
    >
      {composerOpen && (
        <form
          onSubmit={(e) => {
            e.preventDefault();
            sendDraft(true);
          }}
          className="flex items-center gap-1.5 border-b border-border/50 px-2 py-1.5"
        >
          <input
            ref={inputRef}
            type="text"
            value={draft}
            onChange={(e) => setDraft(e.target.value)}
            placeholder={t("terminal.mobileInputPlaceholder")}
            autoCapitalize="off"
            autoComplete="off"
            autoCorrect="off"
            spellCheck={false}
            enterKeyHint="send"
            className="h-9 min-w-0 flex-1 rounded-md border border-border bg-background px-2.5 font-mono text-sm text-foreground outline-none focus:border-primary"
          />
          <button
            type="button"
            onPointerDown={keepKeyboardFocus}
            onClick={() => sendDraft(false)}
            disabled={!draft}
            title={t("terminal.mobileSendRaw")}
            className="flex h-9 shrink-0 cursor-pointer items-center justify-center rounded-md border border-border bg-background px-2.5 text-xs font-medium text-foreground disabled:opacity-40"
          >
            {t("terminal.mobileSendRaw")}
          </button>
          <button
            type="submit"
            onPointerDown={keepKeyboardFocus}
            className="flex h-9 shrink-0 cursor-pointer items-center justify-center rounded-md bg-primary px-3 text-xs font-medium text-primary-foreground"
          >
            {t("terminal.mobileSend")}
          </button>
        </form>
      )}

      <div className="scrollbar-none flex items-center gap-1.5 overflow-x-auto px-2 py-1.5">
        <button
          type="button"
          aria-pressed={composerOpen}
          aria-label={t("terminal.mobileInputToggle")}
          title={t("terminal.mobileInputToggle")}
          onClick={() => {
            setComposerOpen((open) => {
              const next = !open;
              if (next) setTimeout(() => inputRef.current?.focus(), 30);
              else setTimeout(() => onFocusTerminal(), 30);
              return next;
            });
          }}
          className={cn(
            "flex min-h-[34px] min-w-10 shrink-0 cursor-pointer items-center justify-center gap-1 rounded-[10px] border px-2.5 text-xs font-medium shadow-[var(--shadow-small)] transition-all active:scale-[0.97] pointer-coarse:min-h-10",
            composerOpen
              ? "border-primary bg-primary text-primary-foreground"
              : "border-border/70 bg-[var(--raised)] text-foreground",
          )}
        >
          <Icon name="Terminal" className="size-3.5" />
          <span>{t("terminal.mobileInputShort")}</span>
        </button>

        <button
          type="button"
          aria-pressed={modifiers.ctrl}
          onPointerDown={keepKeyboardFocus}
          onClick={() => {
            onToggleModifier("ctrl");
            if (!composerOpen) onFocusTerminal();
          }}
          className={cn(
            "min-h-[34px] min-w-11 shrink-0 cursor-pointer rounded-[10px] border px-2.5 py-1.5 text-[0.8rem] font-medium shadow-[var(--shadow-small)] transition-all active:scale-[0.97] pointer-coarse:min-h-10",
            modifiers.ctrl
              ? "border-primary bg-primary text-primary-foreground"
              : "border-border/70 bg-[var(--raised)] text-foreground",
          )}
        >
          Ctrl
        </button>

        <button
          type="button"
          aria-pressed={modifiers.alt}
          onPointerDown={keepKeyboardFocus}
          onClick={() => {
            onToggleModifier("alt");
            if (!composerOpen) onFocusTerminal();
          }}
          className={cn(
            "min-h-[34px] min-w-11 shrink-0 cursor-pointer rounded-[10px] border px-2.5 py-1.5 text-[0.8rem] font-medium shadow-[var(--shadow-small)] transition-all active:scale-[0.97] pointer-coarse:min-h-10",
            modifiers.alt
              ? "border-primary bg-primary text-primary-foreground"
              : "border-border/70 bg-[var(--raised)] text-foreground",
          )}
        >
          Alt
        </button>

        {MOBILE_KEYS.map((k) => (
          <button
            key={k.label}
            type="button"
            aria-label={k.ariaLabel ?? k.label}
            onPointerDown={keepKeyboardFocus}
            onClick={() => {
              onSendData(k.key);
              if (!composerOpen) onFocusTerminal();
            }}
            className="min-h-[34px] min-w-11 shrink-0 cursor-pointer rounded-[10px] border border-border/70 bg-[var(--raised)] px-2.5 py-1.5 font-mono text-[0.78rem] text-foreground shadow-[var(--shadow-small)] transition-all active:scale-[0.97] active:bg-state-active pointer-coarse:min-h-10"
          >
            {k.label}
          </button>
        ))}

        <button
          type="button"
          onPointerDown={keepKeyboardFocus}
          onClick={() => void handlePaste()}
          className="min-h-[34px] min-w-11 shrink-0 cursor-pointer rounded-lg border border-border bg-background px-2.5 py-1.5 text-[0.8rem] text-foreground active:bg-state-active max-md:pointer-coarse:min-h-10"
        >
          {t("terminal.mobilePaste")}
        </button>
      </div>
    </div>
  );
}
