import { cn } from "../../lib/utils";
import { getMeterTone, type MeterTone } from "./format";

const BAR_COLORS: Record<MeterTone, string> = {
  good: "bg-success",
  warn: "bg-attention",
  crit: "bg-destructive",
};

const TEXT_COLORS: Record<MeterTone, string> = {
  good: "text-foreground",
  warn: "text-warning-text",
  crit: "text-destructive-text",
};

/** Beszel-style compact tabular percentage + slim threshold progress bar. */
export function MetricMeter({
  value,
  warn = 65,
  crit = 90,
  label,
  ariaLabel,
  compact = false,
  className,
}: {
  value?: number | null;
  warn?: number;
  crit?: number;
  label?: string;
  ariaLabel?: string;
  compact?: boolean;
  className?: string;
}) {
  if (value === undefined || value === null || !Number.isFinite(value)) {
    return (
      <div className={cn("flex items-center gap-2", compact ? "w-24" : "min-w-28", className)}>
        <span className="w-11 shrink-0 text-right text-xs text-muted-foreground tabular-nums">—</span>
        <div className="h-1.5 min-w-8 flex-1 overflow-hidden rounded-full bg-surface-recessed" />
      </div>
    );
  }
  const clamped = Math.max(0, Math.min(100, value));
  const tone = getMeterTone(clamped, warn, crit);
  return (
    <div className={cn("flex items-center gap-2", compact ? "w-24" : "min-w-28", className)}>
      <span
        className={cn(
          "w-11 shrink-0 text-right tabular-nums",
          compact ? "text-xs font-medium" : "text-xs font-semibold",
          TEXT_COLORS[tone],
        )}
      >
        {label ?? `${clamped.toFixed(clamped >= 100 ? 0 : 1)}%`}
      </span>
      <div
        className="h-1.5 min-w-8 flex-1 overflow-hidden rounded-full bg-surface-recessed"
        role="progressbar"
        aria-label={ariaLabel}
        aria-valuenow={Math.round(clamped)}
        aria-valuemin={0}
        aria-valuemax={100}
      >
        <div
          className={cn("h-full rounded-full transition-[width] duration-300", BAR_COLORS[tone])}
          style={{ width: `${clamped}%` }}
        />
      </div>
    </div>
  );
}
