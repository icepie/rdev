import { useEffect, useMemo, useState } from "react";
import {
  triggerClientUpdate,
  type ClientUpdateResult,
  type DeviceInfo,
} from "../lib/api";
import { useI18n } from "../lib/i18n";
import { cn } from "../lib/utils";
import { Badge } from "./badge";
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

export type SwitchableFlavor = "go" | "rust" | "nx";

const ALL_FLAVORS: SwitchableFlavor[] = ["go", "rust", "nx"];

export function detectDeviceFlavor(device: DeviceInfo | null): string {
  if (!device) return "";
  const explicit = (device.clientFlavor || "").trim().toLowerCase();
  if (explicit === "go" || explicit === "rust" || explicit === "nx" || explicit === "android") {
    return explicit;
  }
  if (explicit === "rs") return "rust";
  const version = (device.version || "").trim().toLowerCase();
  if (version.startsWith("go/")) return "go";
  if (version.startsWith("rs/") || version.startsWith("rust/")) return "rust";
  if (version.startsWith("nx/") || version.startsWith("tailremote/")) return "nx";
  if (version.startsWith("android/")) return "android";
  const metricFlavor = (device.metrics?.clientFlavor || "").trim().toLowerCase();
  if (metricFlavor === "rust" || metricFlavor === "rs") return "rust";
  if (metricFlavor === "nx") return "nx";
  if (metricFlavor === "go") return "go";
  return "go";
}

export function DeviceSwitchFlavorDialog({
  target,
  latestReleaseTag,
  onClose,
  onSwitched,
  onUpdateFirst,
}: {
  target: DeviceInfo | null;
  latestReleaseTag?: string;
  onClose: () => void;
  onSwitched?: (device: DeviceInfo, flavor: SwitchableFlavor, result: ClientUpdateResult) => void;
  onUpdateFirst?: (device: DeviceInfo) => void;
}) {
  const { t } = useI18n();
  const currentFlavor = detectDeviceFlavor(target);

  const available = useMemo<SwitchableFlavor[]>(() => {
    if (!target) return [];
    const list = Array.isArray(target.availableFlavors) && target.availableFlavors.length > 0
      ? target.availableFlavors
      : ["go", "rust"];
    return ALL_FLAVORS.filter((f) => list.includes(f));
  }, [target]);

  const [selected, setSelected] = useState<SwitchableFlavor | "">("");
  const [submitting, setSubmitting] = useState(false);
  const [error, setError] = useState("");

  useEffect(() => {
    if (!target) return;
    const firstOther = available.find((f) => f !== currentFlavor) ?? "";
    setSelected(firstOther);
    setSubmitting(false);
    setError("");
  }, [target, available, currentFlavor]);

  const flavorMeta = (flavor: SwitchableFlavor): { label: string; desc: string } => {
    switch (flavor) {
      case "go":
        return { label: t("device.switchFlavorGo"), desc: t("device.switchFlavorGoDesc") };
      case "rust":
        return { label: t("device.switchFlavorRust"), desc: t("device.switchFlavorRustDesc") };
      case "nx":
        return { label: t("device.switchFlavorNx"), desc: t("device.switchFlavorNxDesc") };
    }
  };

  const canSwitch = Boolean(target?.canSwitchFlavor);

  const handleConfirm = async () => {
    if (!target || !selected || selected === currentFlavor || submitting || !canSwitch) return;
    setSubmitting(true);
    setError("");
    try {
      const res = await triggerClientUpdate(
        target.id,
        latestReleaseTag || undefined,
        undefined,
        selected,
      );
      if (res.status === "updating") {
        onSwitched?.(target, selected, res);
        onClose();
        return;
      }
      setError(res.message || t("common.error"));
      setSubmitting(false);
    } catch (err) {
      setError(err instanceof Error ? err.message : t("common.error"));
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
            <Icon name="ArrowReloadHorizontal" className="size-4 text-primary" />
            <span>{t("device.switchFlavorTitle")}</span>
          </DialogTitle>
          <DialogDescription className="break-words sm:truncate">
            {deviceTitle}
          </DialogDescription>
        </DialogHeader>

        {!canSwitch && target && (
          <div
            role="alert"
            className="flex flex-col gap-2 rounded-md border border-warning/30 bg-warning/10 p-3 text-xs text-warning-foreground"
          >
            <div className="flex items-start gap-2">
              <Icon name="AlertTriangle" className="mt-0.5 size-4 shrink-0" />
              <span className="leading-relaxed">{t("device.switchFlavorNeedsUpdate")}</span>
            </div>
            {onUpdateFirst && target.canSelfUpdate && (
              <div className="flex justify-end">
                <Button
                  type="button"
                  size="sm"
                  variant="secondary"
                  onClick={() => {
                    const dev = target;
                    onClose();
                    onUpdateFirst(dev);
                  }}
                >
                  <Icon name="ArrowUp" className="size-3.5" />
                  {t("device.switchFlavorUpdateFirst")}
                </Button>
              </div>
            )}
          </div>
        )}

        <fieldset disabled={submitting || !canSwitch} className="min-w-0 space-y-2.5">
          <div role="radiogroup" aria-label={t("device.switchFlavorTitle")} className="space-y-2">
            {available.map((flavor) => {
              const isCurrent = flavor === currentFlavor;
              const isSelected = selected === flavor;
              const meta = flavorMeta(flavor);
              return (
                <button
                  key={flavor}
                  type="button"
                  role="radio"
                  aria-checked={isSelected}
                  disabled={isCurrent || submitting || !canSwitch}
                  onClick={() => setSelected(flavor)}
                  className={cn(
                    "flex w-full items-start gap-2.5 rounded-md border p-3 text-left transition-colors",
                    isCurrent
                      ? "cursor-default border-border-seam/70 bg-muted/40 opacity-75"
                      : isSelected
                        ? "cursor-pointer border-primary bg-primary/5"
                        : "cursor-pointer border-border-seam bg-card hover:bg-state-hover",
                  )}
                >
                  <span
                    aria-hidden="true"
                    className={cn(
                      "mt-0.5 flex size-4 shrink-0 items-center justify-center rounded-full border",
                      isSelected && !isCurrent ? "border-primary" : "border-muted-foreground/50",
                    )}
                  >
                    {isSelected && !isCurrent && <span className="size-2 rounded-full bg-primary" />}
                  </span>
                  <span className="min-w-0 flex-1 space-y-0.5">
                    <span className="flex items-center gap-2 text-xs font-medium text-foreground max-md:pointer-coarse:text-sm">
                      <span>{meta.label}</span>
                      {isCurrent && (
                        <Badge variant="outline" className="px-1.5 py-0 text-2xs font-normal">
                          {t("device.switchFlavorCurrent")}
                        </Badge>
                      )}
                    </span>
                    <span className="block text-2xs text-muted-foreground max-md:pointer-coarse:text-xs">
                      {meta.desc}
                    </span>
                  </span>
                </button>
              );
            })}
          </div>
          <p className="text-2xs leading-relaxed text-muted-foreground">
            {t("device.switchFlavorNote")}
          </p>
        </fieldset>

        {error && (
          <p role="alert" className="break-words text-xs text-destructive-text">
            {error}
          </p>
        )}

        <DialogFooter className="gap-2 sm:gap-2">
          <Button type="button" variant="outline" disabled={submitting} onClick={onClose}>
            {t("common.cancel")}
          </Button>
          <Button
            type="button"
            disabled={!canSwitch || !selected || selected === currentFlavor || submitting}
            onClick={handleConfirm}
          >
            {submitting && <Icon name="Spinner" className="size-3.5 animate-spin motion-reduce:animate-none" />}
            {submitting ? t("device.switchFlavorSwitching") : t("device.switchFlavorConfirm")}
          </Button>
        </DialogFooter>
      </DialogContent>
    </Dialog>
  );
}
