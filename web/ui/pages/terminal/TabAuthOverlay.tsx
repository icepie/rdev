import { useEffect, useRef } from "react";
import { useDevicePassword } from "../../hooks/use-device-password";
import { useServerCapabilities } from "../../lib/server-capabilities";
import { Button } from "../../components/button";
import { Input } from "../../components/input";
import { Icon } from "../../components/icon";

/* Leaf drop-target for a tab's pane DOM node; reports resizes so the shown
 * terminal refits after divider drags. */
export function LeafHost({
  leafId,
  hostsRef,
  onResize,
}: {
  leafId: string;
  hostsRef: { current: Map<string, HTMLDivElement> };
  onResize: (leafId: string) => void;
}) {
  const ref = useRef<HTMLDivElement>(null);
  useEffect(() => {
    const el = ref.current;
    if (!el) return;
    hostsRef.current.set(leafId, el);
    const observer = new ResizeObserver(() => onResize(leafId));
    observer.observe(el);
    return () => {
      observer.disconnect();
      hostsRef.current.delete(leafId);
    };
  }, [leafId, hostsRef, onResize]);
  return <div ref={ref} className="absolute inset-0" />;
}

/* ── Per-tab device password overlay (in-pane, mirrors the legacy auth box
 * and the Agent page's PasswordDialog behavior). Also mounted by the agent
 * right-panel terminal tabs. ── */

export function TabAuthOverlay({
  deviceId,
  error,
  onSubmit,
  t,
}: {
  deviceId: string;
  error: string;
  onSubmit: (pw: string) => boolean | void;
  t: (k: string, v?: Record<string, string | number>) => string;
}) {
  const { devicePasswordInputsHidden } = useServerCapabilities();
  const { value, setValue, busy, submit } = useDevicePassword({
    device: deviceId,
    error,
    onSubmit,
    clearOnError: true,
  });
  const inputRef = useRef<HTMLInputElement>(null);
  useEffect(() => {
    inputRef.current?.focus();
  }, [deviceId, error]);

  return (
    <div className="absolute inset-0 z-10 flex overflow-y-auto bg-background/90 p-3">
      <div className="page-empty-card">
        <h3 className="mb-1.5 flex items-center justify-center gap-1.5 text-base text-timeline-accent">
          <Icon name="Lock" className="size-4" />
          {t("terminal.authTitle")}
        </h3>
        <p className="mb-4 break-words text-[0.85rem] text-muted-foreground">
          {t("terminal.authDesc", { id: deviceId })}
        </p>
        <form
          onSubmit={(e) => {
            e.preventDefault();
            submit();
          }}
        >
          {!devicePasswordInputsHidden && (
            <Input
              ref={inputRef}
              type="password"
              aria-label={t("common.password")}
              autoFocus
              value={value}
              placeholder={t("terminal.passwordPlaceholder")}
              autoComplete="current-password"
              onChange={(e) => setValue(e.target.value)}
              className="mb-3"
            />
          )}
          <Button
            type="submit"
            className="w-full"
            disabled={busy || (!devicePasswordInputsHidden && !value)}
          >
            {busy ? t("common.connecting") : t("common.connect")}
          </Button>
          <div role="alert" className="mt-2 min-h-[1.2em] text-xs text-destructive-text">
            {error}
          </div>
        </form>
      </div>
    </div>
  );
}
