import { useId, type ReactNode } from "react";
import {
  Area,
  AreaChart,
  CartesianGrid,
  ResponsiveContainer,
  Tooltip,
  XAxis,
  YAxis,
} from "recharts";
import { Card, CardContent, CardHeader, CardTitle } from "../card";
import { cn } from "../../lib/utils";
import { formatClockTime } from "./format";

export interface ChartSeries {
  key: string;
  label: string;
  color: string;
  stackId?: string;
}

export interface ChartPoint {
  ts: number;
  [key: string]: number | string | undefined;
}

export function chartGradientId(uid: string, idx: number): string {
  return `grad-${uid}-${idx}`;
}

/** Beszel-style ChartCard aligned with BB surfaces: semantic title, live reading,
 * always-visible multi-series legend, synced crosshair, and smooth area gradient. */
export function MetricChartCard({
  title,
  value,
  subtitle,
  action,
  data,
  series,
  domain,
  syncId,
  loading = false,
  valueFormatter,
  yTickFormatter,
  emptyLabel,
  height = 200,
  footer,
  bareFooter,
  className,
}: {
  title: string;
  value?: ReactNode;
  subtitle?: ReactNode;
  action?: ReactNode;
  data: ChartPoint[];
  series: ChartSeries[];
  domain?: [number | "auto" | "dataMin", number | "auto" | "dataMax"];
  syncId?: string;
  loading?: boolean;
  valueFormatter: (v: number) => string;
  yTickFormatter?: (v: number) => string;
  emptyLabel: string;
  height?: number;
  footer?: ReactNode;
  /** Optional footer slot that manages its own border/padding (e.g. DisclosureBody). */
  bareFooter?: ReactNode;
  className?: string;
}) {
  const uid = useId().replace(/:/g, "");
  const gradId = (idx: number) => chartGradientId(uid, idx);
  const isDenseOverlap = series.length > 2 && series.every((s) => !s.stackId);
  const topOpacity = isDenseOverlap ? 0.14 : 0.32;
  return (
    <Card className={cn("flex min-w-0 flex-col overflow-hidden", className)}>
      <CardHeader className="flex-row flex-wrap items-start justify-between gap-2 space-y-0 pb-2">
        <div className="min-w-0 flex-1">
          <div className="flex flex-wrap items-center justify-between gap-x-3 gap-y-1">
            <CardTitle className="text-sm font-semibold text-foreground">
              {title}
            </CardTitle>
            {action && <div className="flex shrink-0 items-center gap-1.5">{action}</div>}
          </div>
          {(value !== undefined || subtitle !== undefined) && (
            <div className="mt-1 flex flex-wrap items-baseline gap-x-2.5 gap-y-0.5">
              {value !== undefined && (
                <span className="text-lg font-semibold tracking-tight tabular-nums text-foreground">
                  {value}
                </span>
              )}
              {subtitle !== undefined && (
                <span className="min-w-0 break-words text-xs text-muted-foreground tabular-nums">
                  {subtitle}
                </span>
              )}
            </div>
          )}
          {series.length > 1 && (
            <div
              className="mt-1.5 flex flex-wrap items-center gap-x-3 gap-y-1 text-2xs text-muted-foreground"
              data-chart-legend=""
            >
              {series.map((s) => (
                <span key={s.key} className="inline-flex items-center gap-1.5 whitespace-nowrap">
                  <span
                    className="size-2 shrink-0 rounded-full"
                    style={{ backgroundColor: s.color }}
                    aria-hidden="true"
                  />
                  <span>{s.label}</span>
                </span>
              ))}
            </div>
          )}
        </div>
      </CardHeader>
      <CardContent className="flex flex-1 flex-col pt-1">
        {loading && data.length === 0 ? (
          <div
            className="animate-pulse rounded-md bg-surface-recessed motion-reduce:animate-none"
            style={{ height }}
            role="status"
            aria-label={emptyLabel}
          />
        ) : data.length === 0 ? (
          <div
            className="flex items-center justify-center rounded-md border border-dashed border-border-seam text-xs text-muted-foreground"
            style={{ height }}
          >
            {emptyLabel}
          </div>
        ) : (
          <div style={{ height }} className="w-full min-w-0">
            <ResponsiveContainer width="100%" height="100%">
              <AreaChart
                data={data}
                syncId={syncId}
                margin={{ top: 6, right: 14, left: -4, bottom: 0 }}
              >
                <defs>
                  {series.map((s, idx) => (
                    <linearGradient
                      key={s.key}
                      id={gradId(idx)}
                      x1="0"
                      y1="0"
                      x2="0"
                      y2="1"
                    >
                      <stop offset="5%" stopColor={s.color} stopOpacity={topOpacity} />
                      <stop offset="95%" stopColor={s.color} stopOpacity={0.02} />
                    </linearGradient>
                  ))}
                </defs>
                <CartesianGrid
                  vertical={false}
                  stroke="var(--border-seam)"
                  strokeDasharray="3 3"
                  opacity={0.75}
                />
                <XAxis
                  dataKey="ts"
                  type="number"
                  domain={["dataMin", "dataMax"]}
                  tickFormatter={(v) => formatClockTime(Number(v))}
                  tick={{ fontSize: 11, fill: "var(--muted-foreground)" }}
                  tickLine={false}
                  axisLine={false}
                  minTickGap={40}
                />
                <YAxis
                  domain={domain ?? [0, "auto"]}
                  tickFormatter={(v) =>
                    yTickFormatter ? yTickFormatter(Number(v)) : valueFormatter(Number(v))
                  }
                  tick={{ fontSize: 11, fill: "var(--muted-foreground)" }}
                  tickLine={false}
                  axisLine={false}
                  width={58}
                />
                <Tooltip
                  isAnimationActive={false}
                  content={({ active, payload, label }) => {
                    if (!active || !payload || payload.length === 0) return null;
                    return (
                      <div className="rounded-lg border border-border bg-popover px-3 py-2 text-xs text-popover-foreground shadow-md">
                        <div className="mb-1 font-mono text-2xs text-muted-foreground">
                          {formatClockTime(Number(label))}
                        </div>
                        <div className="flex flex-col gap-1">
                          {payload.map((entry) => {
                            const key = String(entry.dataKey ?? "");
                            const meta = series.find((s) => s.key === key);
                            const num = Number(entry.value ?? 0);
                            return (
                              <div
                                key={key}
                                className="flex items-center justify-between gap-4"
                              >
                                <span className="flex items-center gap-1.5 text-muted-foreground">
                                  <span
                                    className="size-2 shrink-0 rounded-full"
                                    style={{ backgroundColor: meta?.color ?? entry.color }}
                                  />
                                  <span>{meta?.label ?? entry.name}</span>
                                </span>
                                <span className="font-medium tabular-nums text-foreground">
                                  {valueFormatter(num)}
                                </span>
                              </div>
                            );
                          })}
                        </div>
                      </div>
                    );
                  }}
                />
                {series.map((s, idx) => (
                  <Area
                    key={s.key}
                    type="monotone"
                    dataKey={s.key}
                    name={s.label}
                    stackId={s.stackId}
                    stroke={s.color}
                    strokeWidth={1.75}
                    fill={`url(#${gradId(idx)})`}
                    isAnimationActive={false}
                    dot={false}
                    activeDot={{ r: 3.5, strokeWidth: 0 }}
                  />
                ))}
              </AreaChart>
            </ResponsiveContainer>
          </div>
        )}
        {footer && <div className="mt-auto border-t border-border-seam pt-2.5">{footer}</div>}
        {bareFooter}
      </CardContent>
    </Card>
  );
}
