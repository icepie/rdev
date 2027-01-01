import { Progress as ProgressPrimitive } from "@base-ui/react/progress"
import { cn } from "../lib/cn"

function Progress({ className, children, value, min = 0, max = 100, ...props }: ProgressPrimitive.Root.Props) {
  // The whole width, moved out of the track by what is missing: a width that changes would lay the page out each frame.
  const missing = value === null ? undefined : Math.min(0, (100 * (value - max)) / (max - min))
  return (
    <ProgressPrimitive.Root
      value={value}
      min={min}
      max={max}
      data-slot="progress"
      className={cn("flex flex-wrap gap-3", className)}
      {...props}
    >
      {children}
      <ProgressTrack>
        <ProgressIndicator style={missing === undefined ? undefined : { width: "100%", translate: `${missing}%` }} />
      </ProgressTrack>
    </ProgressPrimitive.Root>
  )
}

function ProgressTrack({ className, ...props }: ProgressPrimitive.Track.Props) {
  return (
    <ProgressPrimitive.Track
      className={cn("relative flex h-2 w-full items-center overflow-x-hidden rounded-2xl bg-muted", className)}
      data-slot="progress-track"
      {...props}
    />
  )
}

function ProgressIndicator({ className, ...props }: ProgressPrimitive.Indicator.Props) {
  return (
    <ProgressPrimitive.Indicator
      data-slot="progress-indicator"
      className={cn("h-full bg-primary transition-[translate]", className)}
      {...props}
    />
  )
}

function ProgressLabel({ className, ...props }: ProgressPrimitive.Label.Props) {
  return (
    <ProgressPrimitive.Label className={cn("text-sm font-medium", className)} data-slot="progress-label" {...props} />
  )
}

function ProgressValue({ className, ...props }: ProgressPrimitive.Value.Props) {
  return (
    <ProgressPrimitive.Value
      className={cn("ml-auto text-sm text-muted-foreground tabular-nums", className)}
      data-slot="progress-value"
      {...props}
    />
  )
}

/** @public */
export { Progress, ProgressLabel, ProgressValue }
