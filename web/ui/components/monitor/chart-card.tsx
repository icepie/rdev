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

/** Beszel-style ChartCard wrapper: title, live value, subtitle, action slot,
 * and Recharts AreaChart with smooth gradient fill and themed hover tooltip. */
export function MetricChartCard({
  title,
  value,
  subtitle,
  action,
  data,
  series,
  domain,
  valueFormatter,
  yTickFormatter,
  emptyLabel,
  height = 200,
  footer,
  className,
}: {
  title: string;
  value?: ReactNode;
  subtitle?: ReactNode;
  action?: ReactNode;
  data: ChartPoint[];
  series: ChartSeries[];
  domain?: [number | "auto" | "dataMin", number | "auto" | "dataMax"];
  valueFormatter: (v: number) => string;
  yTickFormatter?: (v: number) => string;
  emptyLabel: string;
  height?: number;
  footer?: ReactNode;
  className?: string;
}) {
  const uid = useId().replace(/:/g, "");
  return (
    <Card className={cn("flex min-w-0 flex-col overflow-hidden", className)}>
      <CardHeader className="flex-row flex-wrap items-start justify-between gap-2 space-y-0 pb-2">
        <div className="min-w-0">
          <CardTitle className="text-sm font-medium text-muted-foreground">
            {title}
          </CardTitle>
          {(value !== undefined || subtitle !== undefined) && (
            <div className="mt-1 flex flex-wrap items-baseline gap-x-2.5 gap-y-0.5">
              {value !== undefined && (
                <span className="text-xl font-semibold tracking-tight tabular-nums text-foreground">
                  {value}
                </span>
              )}
              {subtitle !== undefined && (
                <span className="text-xs text-muted-foreground tabular-nums">
                  {subtitle}
                </span>
              )}
            </div>
          )}
        </div>
        {action && <div className="flex shrink-0 items-center gap-1.5">{action}</div>}
      </CardHeader>
      <CardContent className="flex flex-1 flex-col pt-1">
        {data.length === 0 ? (
          <div
            className="flex items-center justify-center rounded-md border border-dashed border-border-seam text-xs text-muted-foreground"
            style={{ height }}
          >
            {emptyLabel}
          </div>
        ) : (
          <div style={{ height }} className="w-full min-w-0">
            <ResponsiveContainer width="100%" height="100%">
              <AreaChart data={data} margin={{ top: 6, right: 6, left: -8, bottom: 0 }}>
                <defs>
                  {series.map((s) => (
                    <linearGradient
                      key={s.key}
                      id={`grad-${uid}-${s.key}`}
                      x1="0"
                      y1="0"
                      x2="0"
                      y2="1"
                    >
                      <stop offset="5%" stopColor={s.color} stopOpacity={0.35} />
                      <stop offset="95%" stopColor={s.color} stopOpacity={0.02} />
                    </linearGradient>
                  ))}
                </defs>
                <CartesianGrid
                  vertical={false}
                  stroke="var(--border-seam)"
                  strokeDasharray="3 3"
                  opacity={0.7}
                />
                <XAxis
                  dataKey="ts"
                  type="number"
                  domain={["dataMin", "dataMax"]}
                  tickFormatter={(v) => formatClockTime(Number(v))}
                  tick={{ fontSize: 11, fill: "var(--muted-foreground)" }}
                  tickLine={false}
                  axisLine={false}
                  minTickGap={36}
                />
                <YAxis
                  domain={domain ?? [0, "auto"]}
                  tickFormatter={(v) =>
                    yTickFormatter ? yTickFormatter(Number(v)) : valueFormatter(Number(v))
                  }
                  tick={{ fontSize: 11, fill: "var(--muted-foreground)" }}
                  tickLine={false}
                  axisLine={false}
                  width={54}
                />
                <Tooltip
                  isAnimationActive={false}
                  content={({ active, payload, label }) => {
                    if (!active || !payload || payload.length === 0) return null;
                    return (
                      <div className="rounded-lg border border-border bg-popover px-3 py-2 text-xs text-popover-foreground shadow-md">
                        <div className="mb-1 font-mono text-[11px] text-muted-foreground">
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
                {series.map((s) => (
                  <Area
                    key={s.key}
                    type="monotone"
                    dataKey={s.key}
                    name={s.label}
                    stackId={s.stackId}
                    stroke={s.color}
                    strokeWidth={1.75}
                    fill={`url(#grad-${uid}-${s.key})`}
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
      </CardContent>
    </Card>
  );
}
