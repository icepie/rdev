import { useEffect, useState } from "react";
import {
  IdentityAPIError,
  offlineDeviceIdentity,
  revokeDeviceIdentity,
} from "../lib/api";
import { useI18n } from "../lib/i18n";
import { cn } from "../lib/utils";
import { Button } from "./button";
import {
  Dialog,
  DialogContent,
  DialogDescription,
  DialogFooter,
  DialogHeader,
  DialogTitle,
} from "./dialog";
import { Icon } from "./icon";

export type DeviceOfflineMode = "offline" | "revoke";

export interface DeviceOfflineTarget {
  id: string;
  displayName?: string;
  deviceIdentity: string;
  online?: boolean;
}

export interface DeviceOfflineResult {
  deviceIdentity: string;
  id: string;
  displayName?: string;
  mode: DeviceOfflineMode;
}

export function DeviceOfflineDialog({
  target,
  initialMode,
  onClose,
  onCompleted,
}: {
  target: DeviceOfflineTarget | null;
  initialMode?: DeviceOfflineMode;
  onClose: () => void;
  onCompleted?: (result: DeviceOfflineResult) => void;
}) {
  const { t } = useI18n();
  const allowTemporary = target?.online !== false;
  const [mode, setMode] = useState<DeviceOfflineMode>("offline");
  const [submitting, setSubmitting] = useState(false);
  const [error, setError] = useState("");

  useEffect(() => {
    if (!target) return;
    const defaultMode: DeviceOfflineMode =
      initialMode && (initialMode === "revoke" || target.online !== false)
        ? initialMode
        : target.online === false
          ? "revoke"
          : "offline";
    setMode(defaultMode);
    setSubmitting(false);
    setError("");
  }, [target, initialMode]);

  const handleConfirm = async () => {
    if (!target || submitting) return;
    setSubmitting(true);
    setError("");
    try {
      if (mode === "revoke") {
        await revokeDeviceIdentity(target.deviceIdentity);
      } else {
        await offlineDeviceIdentity(target.deviceIdentity);
      }
      onCompleted?.({
        deviceIdentity: target.deviceIdentity,
        id: target.id,
        displayName: target.displayName,
        mode,
      });
      onClose();
    } catch (err) {
      if (err instanceof IdentityAPIError) {
        if (err.status === 404) {
          setError(t("device.identityNotFound"));
        } else if (err.status === 503) {
          setError(t("device.registryUnavailable"));
        } else if (err.status === 400) {
          setError(t("device.offlineInvalid"));
        } else {
          setError(err.message || t("common.error"));
        }
      } else {
        setError(err instanceof Error ? err.message : t("common.error"));
      }
      setSubmitting(false);
    }
  };

  const deviceTitle = target
    ? target.displayName && target.displayName !== target.id
      ? `${target.displayName} (${target.id})`
      : target.id
    : "";

  return (
    <Dialog open={Boolean(target)} onOpenChange={(open) => { if (!open && !submitting) onClose(); }}>
      <DialogContent className="sm:max-w-md">
        <DialogHeader>
          <DialogTitle className="flex items-center gap-2">
            <Icon
              name={mode === "revoke" ? "AlertTriangle" : "Unavailable"}
              className={cn(
                "size-4",
                mode === "revoke" ? "text-destructive-text" : "text-muted-foreground",
              )}
            />
            <span>{t("device.offlineTitle")}</span>
          </DialogTitle>
          <DialogDescription className="break-words sm:truncate">
            {deviceTitle}
          </DialogDescription>
        </DialogHeader>

        <fieldset disabled={submitting} className="min-w-0 space-y-2.5">
          <div role="radiogroup" aria-label={t("device.offlineTitle")} className="space-y-2">
            {allowTemporary && (
              <button
                type="button"
                role="radio"
                aria-checked={mode === "offline"}
                onClick={() => setMode("offline")}
                className={cn(
                  "flex w-full cursor-pointer items-start gap-2.5 rounded-md border p-3 text-left transition-colors",
                  mode === "offline"
                    ? "border-primary bg-primary/5"
                    : "border-border-seam bg-card hover:bg-state-hover",
                )}
              >
                <span
                  aria-hidden="true"
                  className={cn(
                    "mt-0.5 flex size-4 shrink-0 items-center justify-center rounded-full border",
                    mode === "offline" ? "border-primary" : "border-muted-foreground/50",
                  )}
                >
                  {mode === "offline" && <span className="size-2 rounded-full bg-primary" />}
                </span>
                <span className="min-w-0 flex-1 space-y-0.5">
                  <span className="block text-xs font-medium text-foreground max-md:pointer-coarse:text-sm">
                    {t("device.offlineModeTemporary")}
                  </span>
                  <span className="block text-2xs text-muted-foreground max-md:pointer-coarse:text-xs">
                    {t("device.offlineModeTemporaryDesc")}
                  </span>
                </span>
              </button>
            )}

            <button
              type="button"
              role="radio"
              aria-checked={mode === "revoke"}
              onClick={() => setMode("revoke")}
              className={cn(
                "flex w-full cursor-pointer items-start gap-2.5 rounded-md border p-3 text-left transition-colors",
                mode === "revoke"
                  ? "border-destructive/60 bg-destructive/5"
                  : "border-border-seam bg-card hover:bg-state-hover",
              )}
            >
              <span
                aria-hidden="true"
                className={cn(
                  "mt-0.5 flex size-4 shrink-0 items-center justify-center rounded-full border",
                  mode === "revoke" ? "border-destructive" : "border-muted-foreground/50",
                )}
              >
                {mode === "revoke" && <span className="size-2 rounded-full bg-destructive" />}
              </span>
              <span className="min-w-0 flex-1 space-y-0.5">
                <span className="block text-xs font-medium text-destructive-text max-md:pointer-coarse:text-sm">
                  {t("device.offlineModeRevoke")}
                </span>
                <span className="block text-2xs text-muted-foreground max-md:pointer-coarse:text-xs">
                  {t("device.offlineModeRevokeDesc")}
                </span>
              </span>
            </button>
          </div>

          {error && (
            <div
              role="alert"
              className="rounded-md border border-destructive/40 bg-destructive/5 px-2.5 py-2 text-xs text-destructive-text"
            >
              {error}
            </div>
          )}
        </fieldset>

        <DialogFooter>
          <Button type="button" variant="outline" size="sm" className="max-md:pointer-coarse:h-10" disabled={submitting} onClick={onClose}>
            {t("common.cancel")}
          </Button>
          <Button
            type="button"
            variant={mode === "revoke" ? "destructive" : "default"}
            size="sm"
            className="max-md:pointer-coarse:h-10"
            disabled={submitting}
            onClick={handleConfirm}
          >
            {submitting && <Icon name="Spinner" className="size-3.5 animate-spin motion-reduce:animate-none" />}
            {mode === "revoke" ? t("device.revokeConfirm") : t("device.offlineConfirm")}
          </Button>
        </DialogFooter>
      </DialogContent>
    </Dialog>
  );
}
