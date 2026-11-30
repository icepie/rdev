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
  compact = false,
  className,
}: {
  value?: number | null;
  warn?: number;
  crit?: number;
  label?: string;
  compact?: boolean;
  className?: string;
}) {
  if (value === undefined || value === null || !Number.isFinite(value)) {
    return <span className={cn("text-xs text-muted-foreground tabular-nums", className)}>-</span>;
  }
  const clamped = Math.max(0, Math.min(100, value));
  const tone = getMeterTone(clamped, warn, crit);
  return (
    <div className={cn("flex items-center gap-2", compact ? "min-w-20" : "min-w-24", className)}>
      <span
        className={cn(
          "shrink-0 tabular-nums",
          compact ? "w-10 text-xs font-medium" : "w-11 text-xs font-semibold",
          TEXT_COLORS[tone],
        )}
      >
        {label ?? `${clamped.toFixed(clamped >= 100 ? 0 : 1)}%`}
      </span>
      <div
        className="h-1.5 min-w-10 flex-1 overflow-hidden rounded-full bg-muted"
        role="progressbar"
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
