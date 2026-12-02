import { useEffect, useState } from "react";
import type { DeviceRegion } from "../lib/api";
import { getRegionName, normalizeRegionCode } from "../lib/regions";
import { cn } from "../lib/utils";
import { Icon } from "./icon";

export function CountryFlag({
  code,
  className,
  showFallback = false,
}: {
  code?: string | null;
  className?: string;
  showFallback?: boolean;
}) {
  const norm = normalizeRegionCode(code);
  const [failed, setFailed] = useState(false);

  useEffect(() => {
    setFailed(false);
  }, [norm]);

  if (!norm) {
    if (!showFallback) return null;
    return (
      <Icon
        name="Globe"
        className={cn("size-3.5 shrink-0 text-muted-foreground", className)}
        aria-hidden="true"
      />
    );
  }

  if (norm === "LAN") {
    return (
      <span
        aria-hidden="true"
        className={cn(
          "inline-flex h-[14px] w-[19px] shrink-0 items-center justify-center rounded-[2px] bg-surface-recessed text-muted-foreground ring-1 ring-border-seam",
          className,
        )}
      >
        <svg viewBox="0 0 16 12" fill="none" className="h-[10px] w-[13px]" aria-hidden="true">
          <rect x="1.5" y="1.5" width="5" height="3.5" rx="0.8" stroke="currentColor" strokeWidth="1.2" />
          <rect x="9.5" y="1.5" width="5" height="3.5" rx="0.8" stroke="currentColor" strokeWidth="1.2" />
          <rect x="5.5" y="7" width="5" height="3.5" rx="0.8" stroke="currentColor" strokeWidth="1.2" />
          <path d="M4 5v1h8V5M8 6v1" stroke="currentColor" strokeWidth="1.1" strokeLinecap="round" />
        </svg>
      </span>
    );
  }

  if (failed) {
    return (
      <span
        aria-hidden="true"
        className={cn(
          "inline-flex h-[14px] min-w-[19px] shrink-0 items-center justify-center rounded-[2px] bg-surface-recessed px-0.5 font-mono text-[9px] font-semibold leading-none text-muted-foreground ring-1 ring-border-seam",
          className,
        )}
      >
        {norm}
      </span>
    );
  }

  return (
    <img
      src={`/flags/${norm.toLowerCase()}.svg`}
      alt=""
      aria-hidden="true"
      loading="lazy"
      decoding="async"
      onError={() => setFailed(true)}
      className={cn(
        "inline-block h-[14px] w-[19px] shrink-0 rounded-[2px] object-cover ring-1 ring-black/10 dark:ring-white/15",
        className,
      )}
    />
  );
}

export function formatRegionTooltip(
  region: DeviceRegion | null | undefined,
  lang: string,
  t: (k: string) => string,
): string {
  if (!region) return "";
  const isZh = lang.toLowerCase().startsWith("zh");
  const name = getRegionName(region.countryCode, lang);
  const city = isZh ? region.cityZh || region.city : region.city || region.cityZh;
  const parts: string[] = [];
  if (name) {
    const codeSuffix = region.countryCode && region.countryCode !== "LAN" ? ` (${region.countryCode})` : "";
    parts.push(`${name}${codeSuffix}`);
  }
  if (region.label) {
    parts.push(region.label);
  } else if (city) {
    parts.push(city);
  }
  if (region.source === "manual") {
    parts.push(t("region.sourceManual"));
  } else if (region.source === "lan") {
    parts.push(t("region.sourceLan"));
  } else if (region.source === "geoip") {
    parts.push(t("region.sourceAuto"));
  }
  if (region.ip) {
    parts.push(region.ip);
  }
  return parts.join(" · ");
}
