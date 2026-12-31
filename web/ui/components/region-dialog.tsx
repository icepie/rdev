import { useEffect, useMemo, useState } from "react";
import type { DeviceRegion } from "../lib/api";
import { useI18n } from "../lib/i18n";
import {
  getAllRegionOptions,
  getRegionName,
  normalizeRegionCode,
  POPULAR_REGION_CODES,
  updateDeviceRegion,
} from "../lib/regions";
import { cn } from "../lib/utils";
import { Button } from "./button";
import { CountryFlag } from "./country-flag";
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

export interface RegionDialogTarget {
  id: string;
  displayName?: string;
  region?: DeviceRegion | null;
}

export function RegionDialog({
  target,
  onClose,
  onSaved,
}: {
  target: RegionDialogTarget | null;
  onClose: () => void;
  onSaved?: (deviceId: string, region: DeviceRegion | null) => void;
}) {
  const i18n = useI18n();
  const t = i18n.t;
  const lang = i18n.lang || "en";
  const isZh = lang.toLowerCase().startsWith("zh");

  const [selectedCode, setSelectedCode] = useState("");
  const [label, setLabel] = useState("");
  const [query, setQuery] = useState("");
  const [saving, setSaving] = useState(false);
  const [error, setError] = useState("");

  useEffect(() => {
    if (!target) return;
    setSelectedCode(target.region?.source === "manual" ? normalizeRegionCode(target.region.countryCode) : "");
    setLabel(target.region?.label || "");
    setQuery("");
    setError("");
    setSaving(false);
  }, [target]);

  const allOptions = useMemo(() => getAllRegionOptions(), []);
  const filteredOptions = useMemo(() => {
    const q = query.trim().toLowerCase();
    if (!q) return allOptions;
    return allOptions.filter(
      (opt) =>
        opt.code.toLowerCase().includes(q) ||
        opt.zh.toLowerCase().includes(q) ||
        opt.en.toLowerCase().includes(q),
    );
  }, [allOptions, query]);

  const handleSave = async () => {
    if (!target || saving) return;
    setSaving(true);
    setError("");
    try {
      const res = await updateDeviceRegion(target.id, {
        countryCode: selectedCode,
        label: label.trim(),
      });
      onSaved?.(target.id, res.region);
      if (res.error) {
        setError(t("region.syncFailed"));
        setSaving(false);
        return;
      }
      onClose();
    } catch (err) {
      setError(err instanceof Error ? err.message : t("common.error"));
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
      <DialogContent className="sm:max-w-lg">
        <DialogHeader>
          <DialogTitle className="flex items-center gap-2">
            <Icon name="Globe" className="size-4 text-muted-foreground" />
            <span>{t("region.dialogTitle")}</span>
          </DialogTitle>
          <DialogDescription className="truncate">
            {deviceTitle}
            {target?.region?.ip ? ` · ${target.region.ip}` : ""}
          </DialogDescription>
        </DialogHeader>

        <fieldset disabled={saving} className="min-w-0 space-y-3 py-1">
          {/* Quick-pick popular regions */}
          <div className="space-y-1.5">
            <Label className="text-xs text-muted-foreground">{t("region.quickPick")}</Label>
            <div className="flex flex-wrap gap-1.5">
              <Button
                type="button"
                size="sm"
                variant={!selectedCode ? "default" : "outline"}
                aria-pressed={!selectedCode}
                onClick={() => setSelectedCode("")}
                className="h-7 text-xs"
              >
                {t("region.sourceAuto")}
                {target?.region?.source !== "manual" && target?.region?.countryCode
                  ? ` · ${getRegionName(target.region.countryCode, lang)}`
                  : ""}
              </Button>
              {POPULAR_REGION_CODES.map((code) => {
                const active = selectedCode === code;
                return (
                  <button
                    key={code}
                    type="button"
                    aria-pressed={active}
                    onClick={() => setSelectedCode(code)}
                    className={cn(
                      "inline-flex cursor-pointer items-center gap-1.5 rounded-md border px-2 py-1 text-xs transition-colors",
                      active
                        ? "border-primary bg-primary/10 font-medium text-foreground"
                        : "border-border-seam bg-card text-muted-foreground hover:bg-state-hover hover:text-foreground",
                    )}
                  >
                    <CountryFlag code={code} />
                    <span>{getRegionName(code, lang)}</span>
                  </button>
                );
              })}
            </div>
          </div>

          {/* Searchable full country/region list */}
          <div className="space-y-1.5">
            <Label htmlFor="rdev-region-search" className="text-xs text-muted-foreground">
              {t("region.countryLabel")}
            </Label>
            <div className="relative">
              <Icon
                name="Search"
                className="pointer-events-none absolute left-2.5 top-1/2 size-3.5 -translate-y-1/2 text-muted-foreground"
              />
              <Input
                id="rdev-region-search"
                value={query}
                onChange={(e) => setQuery(e.target.value)}
                placeholder={t("region.searchPlaceholder")}
                className="h-9 pl-8 text-sm sm:h-8 sm:text-xs max-md:pointer-coarse:h-10 max-md:pointer-coarse:text-base"
              />
            </div>
            <div className="scrollbar-thin max-h-44 overflow-y-auto rounded-md border border-border-seam bg-surface-raised/40 p-1">
              {filteredOptions.length === 0 ? (
                <div className="px-2 py-4 text-center text-xs text-muted-foreground">
                  {t("rail.noMatches")}
                </div>
              ) : (
                <div className="grid grid-cols-1 gap-0.5 sm:grid-cols-2">
                  {filteredOptions.map((opt) => {
                    const active = selectedCode === opt.code;
                    const primary = isZh ? opt.zh : opt.en;
                    return (
                      <button
                        key={opt.code}
                        type="button"
                        aria-pressed={active}
                        onClick={() => setSelectedCode(opt.code)}
                        className={cn(
                          "flex cursor-pointer items-center gap-2 rounded px-2 py-1.5 text-left text-xs transition-colors",
                          active
                            ? "bg-primary/15 font-medium text-foreground"
                            : "text-foreground/90 hover:bg-state-hover",
                        )}
                      >
                        <CountryFlag code={opt.code} />
                        <span className="min-w-0 flex-1 truncate">{primary}</span>
                        <span className="shrink-0 font-mono text-2xs text-muted-foreground">{opt.code}</span>
                      </button>
                    );
                  })}
                </div>
              )}
            </div>
          </div>

          {/* Optional datacenter/ISP/city note */}
          <div className="space-y-1.5">
            <Label htmlFor="rdev-region-note" className="text-xs text-muted-foreground">
              {t("region.noteLabel")}
            </Label>
            <Input
              id="rdev-region-note"
              value={label}
              maxLength={64}
              onChange={(e) => setLabel(e.target.value)}
              placeholder={t("region.notePlaceholder")}
              className="h-9 text-sm sm:h-8 sm:text-xs max-md:pointer-coarse:h-10 max-md:pointer-coarse:text-base"
            />
          </div>

          {error && (
            <p role="alert" className="text-xs text-destructive-text">
              {error}
            </p>
          )}
        </fieldset>

        <DialogFooter className="flex-col-reverse gap-2 sm:flex-row sm:items-center sm:justify-between">
          <Button
            type="button"
            variant="ghost"
            size="sm"
            disabled={saving}
            onClick={() => { setSelectedCode(""); setLabel(""); setQuery(""); }}
            className="text-xs text-muted-foreground hover:text-foreground max-md:pointer-coarse:h-10"
          >
            <Icon name="Refresh" className="size-3.5" />
            {t("region.clearAll")}
          </Button>
          <div className="grid grid-cols-2 gap-2 sm:flex sm:items-center sm:justify-end">
            <Button type="button" variant="outline" size="sm" className="max-md:pointer-coarse:h-10" disabled={saving} onClick={onClose}>
              {t("common.cancel")}
            </Button>
            <Button
              type="button"
              size="sm"
              className="max-md:pointer-coarse:h-10"
              disabled={saving}
              onClick={handleSave}
            >
              {saving && <Icon name="Spinner" className="size-3.5 animate-spin motion-reduce:animate-none" />}
              {t("region.save")}
            </Button>
          </div>
        </DialogFooter>
      </DialogContent>
    </Dialog>
  );
}
