import { cn } from "../../lib/utils";

/** Unified online/offline status dot shared by Dashboard and Monitor. */
export function StatusDot({
  online = true,
  pulse = false,
  tone,
  className,
}: {
  online?: boolean;
  pulse?: boolean;
  tone?: "success" | "warning" | "destructive" | "muted";
  className?: string;
}) {
  const resolved = tone ?? (online ? "success" : "destructive");
  const color =
    resolved === "success"
      ? "bg-success"
      : resolved === "warning"
        ? "bg-attention"
        : resolved === "muted"
          ? "bg-muted-foreground/45"
          : "bg-destructive";
  return (
    <span className={cn("relative inline-flex size-2 shrink-0", className)} aria-hidden="true">
      {pulse && (
        <span
          className={cn(
            "absolute inline-flex size-full animate-ping rounded-full opacity-55 motion-reduce:animate-none",
            color,
          )}
        />
      )}
      <span className={cn("relative inline-flex size-full rounded-full", color)} />
    </span>
  );
}
