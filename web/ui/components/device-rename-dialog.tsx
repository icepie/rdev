import { type FormEvent, useEffect, useState } from "react";
import { IdentityAPIError, renameDeviceIdentity } from "../lib/api";
import { useI18n } from "../lib/i18n";
import { useIsCompactViewport } from "./hooks/use-compact-viewport";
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
import { Input } from "./input";
import { Label } from "./label";

export const DEVICE_ID_PATTERN = /^[A-Za-z0-9._-]{1,64}$/;
export const MAX_DISPLAY_NAME_RUNES = 128;

export interface DeviceRenameTarget {
  id: string;
  displayName?: string;
  deviceIdentity: string;
  online?: boolean;
}

export interface DeviceRenameResult {
  deviceIdentity: string;
  oldClientId: string;
  newClientId: string;
  newDisplayName?: string;
}

export function DeviceRenameDialog({
  target,
  onClose,
  onRenamed,
}: {
  target: DeviceRenameTarget | null;
  onClose: () => void;
  onRenamed?: (result: DeviceRenameResult) => void;
}) {
  const { t } = useI18n();
  const isCompact = useIsCompactViewport();
  const initialDisplayName = target
    ? target.displayName && target.displayName !== target.id
      ? target.displayName
      : ""
    : "";
  const [displayName, setDisplayName] = useState("");
  const [clientId, setClientId] = useState("");
  const [saving, setSaving] = useState(false);
  const [error, setError] = useState("");

  useEffect(() => {
    if (!target) return;
    setDisplayName(
      target.displayName && target.displayName !== target.id
        ? target.displayName
        : "",
    );
    setClientId(target.id);
    setSaving(false);
    setError("");
  }, [target]);

  const trimmedDisplayName = displayName.trim();
  const trimmedClientId = clientId.trim();
  const displayNameRunes = Array.from(trimmedDisplayName).length;
  const displayNameValid = displayNameRunes <= MAX_DISPLAY_NAME_RUNES;
  const clientIdValid = DEVICE_ID_PATTERN.test(trimmedClientId);

  const displayNameChanged = target !== null && trimmedDisplayName !== initialDisplayName;
  const clientIdChanged = target !== null && trimmedClientId !== target.id;
  const hasChanges = displayNameChanged || clientIdChanged;
  const canSubmit = Boolean(target) && hasChanges && displayNameValid && clientIdValid && !saving;

  const handleSubmit = async (event?: FormEvent) => {
    event?.preventDefault();
    if (!target || !canSubmit) return;
    setSaving(true);
    setError("");
    try {
      await renameDeviceIdentity({
        deviceIdentity: target.deviceIdentity,
        ...(clientIdChanged ? { newClientId: trimmedClientId } : {}),
        ...(displayNameChanged ? { newDisplayName: trimmedDisplayName } : {}),
      });
      onRenamed?.({
        deviceIdentity: target.deviceIdentity,
        oldClientId: target.id,
        newClientId: clientIdChanged ? trimmedClientId : target.id,
        newDisplayName: displayNameChanged ? trimmedDisplayName : target.displayName,
      });
      onClose();
    } catch (err) {
      if (err instanceof IdentityAPIError) {
        if (err.status === 409) {
          setError(t("device.renameConflict"));
        } else if (err.status === 404) {
          setError(t("device.identityNotFound"));
        } else if (err.status === 503) {
          setError(t("device.registryUnavailable"));
        } else if (err.status === 400) {
          setError(t("device.renameInvalid"));
        } else {
          setError(err.message || t("common.error"));
        }
      } else {
        setError(err instanceof Error ? err.message : t("common.error"));
      }
      setSaving(false);
    }
  };

  const deviceTitle = target
    ? target.displayName && target.displayName !== target.id
      ? `${target.displayName} (${target.id})`
      : target.id
    : "";

  return (
    <Dialog open={Boolean(target)} onOpenChange={(open) => { if (!open && !saving) onClose(); }}>
      <DialogContent className="sm:max-w-md">
        <form onSubmit={handleSubmit} className="min-w-0 space-y-4">
          <DialogHeader>
            <DialogTitle className="flex items-center gap-2">
              <Icon name="Edit" className="size-4 shrink-0 text-muted-foreground" />
              <span>{t("device.renameTitle")}</span>
            </DialogTitle>
            <DialogDescription className="break-words sm:truncate">
              {deviceTitle}
            </DialogDescription>
          </DialogHeader>

          <fieldset disabled={saving} className="min-w-0 space-y-3">
            <div className="space-y-1.5">
              <div className="flex items-center justify-between gap-2">
                <Label htmlFor="rdev-device-display-name" className="text-xs text-muted-foreground">
                  {t("device.displayNameLabel")}
                </Label>
                {displayName.trim() !== "" && (
                  <button
                    type="button"
                    onClick={() => setDisplayName("")}
                    className="cursor-pointer text-2xs text-muted-foreground underline-offset-2 hover:text-foreground hover:underline max-md:pointer-coarse:py-1 max-md:pointer-coarse:text-xs"
                  >
                    {t("device.resetDisplayName")}
                  </button>
                )}
              </div>
              <Input
                id="rdev-device-display-name"
                value={displayName}
                onChange={(e) => setDisplayName(e.target.value)}
                placeholder={t("device.displayNamePlaceholder")}
                maxLength={MAX_DISPLAY_NAME_RUNES}
                className="h-9 text-sm sm:h-8 sm:text-xs max-md:pointer-coarse:h-10 max-md:pointer-coarse:text-base"
                autoFocus={!isCompact}
              />
              <p className="text-2xs text-muted-foreground">
                {displayNameValid
                  ? t("device.displayNameHint")
                  : t("device.displayNameTooLong")}
              </p>
            </div>

            <div className="space-y-1.5">
              <Label htmlFor="rdev-device-client-id" className="text-xs text-muted-foreground">
                {t("device.clientIdLabel")}
              </Label>
              <Input
                id="rdev-device-client-id"
                value={clientId}
                onChange={(e) => setClientId(e.target.value)}
                placeholder={target?.id || ""}
                maxLength={64}
                spellCheck={false}
                className="h-9 font-mono text-sm sm:h-8 sm:text-xs max-md:pointer-coarse:h-10 max-md:pointer-coarse:text-base"
              />
              <p className={clientIdValid ? "text-2xs text-muted-foreground" : "text-2xs text-destructive-text"}>
                {clientIdValid ? t("device.clientIdHint") : t("device.clientIdInvalid")}
              </p>
            </div>

            {target?.online !== false && (
              <div className="flex items-start gap-2 rounded-md border border-border-seam bg-surface-raised/50 px-2.5 py-2 text-2xs text-muted-foreground">
                <Icon name="Info" className="mt-0.5 size-3.5 shrink-0" />
                <span>{t("device.renameReconnectNote")}</span>
              </div>
            )}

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
            <Button type="button" variant="outline" size="sm" className="max-md:pointer-coarse:h-10" disabled={saving} onClick={onClose}>
              {t("common.cancel")}
            </Button>
            <Button type="submit" size="sm" className="max-md:pointer-coarse:h-10" disabled={!canSubmit}>
              {saving && <Icon name="Spinner" className="size-3.5 animate-spin motion-reduce:animate-none" />}
              {t("device.renameSave")}
            </Button>
          </DialogFooter>
        </form>
      </DialogContent>
    </Dialog>
  );
}
