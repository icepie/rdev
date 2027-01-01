import * as React from "react"
import { cn } from "../lib/cn"

import { Collapsible, CollapsibleContent, CollapsibleTrigger } from "./collapsible"
import { ChevronDownIcon } from "lucide-react"

function Trace({ className, ...props }: React.ComponentProps<"div">) {
  return (
    <div
      data-slot="trace"
      className={cn(
        "flex w-full min-w-0 flex-col gap-2 *:has-[>[data-slot=trace-line]]:flex *:has-[>[data-slot=trace-line]]:w-fit *:has-[>[data-slot=trace-line]]:max-w-full *:has-[>[data-slot=trace-line]]:min-w-0 *:has-[>[data-slot=trace-line]]:rounded-lg *:has-[>[data-slot=trace-line]]:text-left *:has-[>[data-slot=trace-line]]:outline-none",
        className,
      )}
      {...props}
    />
  )
}

function TraceLine({
  className,
  status,
  ...props
}: React.ComponentProps<"span"> & {
  status?: "running" | "error" | "pending"
}) {
  return (
    <span
      data-slot="trace-line"
      data-status={status}
      className={cn(
        "flex w-fit max-w-full min-w-0 items-center gap-2 text-sm text-muted-foreground transition-colors in-[a,button]:cursor-pointer [@media(hover:hover)]:in-[a:hover,button:hover]:text-foreground data-[status=error]:text-destructive [@media(hover:hover)]:data-[status=error]:in-[a:hover,button:hover]:text-destructive data-[status=pending]:opacity-60",
        className,
      )}
      {...props}
    />
  )
}

function TraceIcon({ className, ...props }: React.ComponentProps<"span">) {
  return (
    <span
      data-slot="trace-icon"
      aria-hidden="true"
      className={cn(
        "flex size-4 shrink-0 items-center justify-center [&_svg]:pointer-events-none [&_svg:not([class*='size-'])]:size-4 [[data-slot=trace-title]~&]:-ml-1",
        className,
      )}
      {...props}
    />
  )
}

/** The shapes the star goes through: how many rays, how far they reach, how thick they are, and their turn in degrees. */
const STARS = [
  [1, 0, 3, 0],
  [4, 3.2, 1.8, 0],
  [8, 4.8, 1.5, 0],
  [6, 5.8, 1.8, 0],
  [6, 6.6, 1.9, 30],
  [6, 6.4, 2.7, 30],
] as const
const SIZE = 16

/** Before what an agent thinks: a star that grows out of a dot and goes back into it, for as long as its line runs. */
function TraceSpark() {
  return (
    <span
      data-slot="trace-spark"
      aria-hidden="true"
      // All of them are at the same shape, and the light over their words at the same place, so a line that takes the
      // place of another one goes on with both.
      // Not one that is paused, under another page: it would run, and no style could pause it again.
      ref={(el) =>
        el?.parentElement?.getAnimations({ subtree: true }).forEach((goes) => {
          const isLasting = goes instanceof CSSAnimation && /^(spark|shimmer)$/.test(goes.animationName)
          if (isLasting && goes.playState !== "paused") goes.startTime = 0
        })
      }
    >
      <span data-plays="">
        <svg viewBox={`0 0 ${STARS.length * SIZE} ${SIZE}`} stroke="currentColor" strokeLinecap="round">
          {STARS.map(([rays, reach, width, turn], i) => (
            <path
              key={i}
              strokeWidth={width}
              d={Array.from({ length: rays }, (_, ray) => {
                const angle = ((ray / rays) * 360 + turn - 90) * (Math.PI / 180)
                const to = [Math.cos(angle) * reach, Math.sin(angle) * reach].map((n) => n.toFixed(2))
                return `M${(i + 0.5) * SIZE} ${SIZE / 2}l${to.join(" ")}`
              }).join("")}
            />
          ))}
        </svg>
      </span>
    </span>
  )
}

function TraceTitle({ className, ...props }: React.ComponentProps<"span">) {
  return <span data-slot="trace-title" data-plays="" className={cn("min-w-0 truncate", className)} {...props} />
}

function TraceDescription({ className, ...props }: React.ComponentProps<"span">) {
  return (
    <span
      data-slot="trace-description"
      className={cn("shrink-0 text-muted-foreground tabular-nums", className)}
      {...props}
    />
  )
}

function TraceCollapsible({
  className,
  ...props
}: Omit<React.ComponentProps<typeof Collapsible>, "open"> &
  (
    | { open?: undefined }
    | {
        open: boolean
        onOpenChange: NonNullable<React.ComponentProps<typeof Collapsible>["onOpenChange"]>
      }
  )) {
  return (
    <Collapsible data-slot="trace-collapsible" className={cn("flex w-full min-w-0 flex-col", className)} {...props} />
  )
}

/** All of its line can be pressed, not only the words and the arrow right behind them. */
function TraceCollapsibleTrigger({ className, children, ...props }: React.ComponentProps<typeof CollapsibleTrigger>) {
  return (
    <CollapsibleTrigger
      data-slot="trace-collapsible-trigger"
      className={cn(
        "group/trace-collapsible-trigger flex w-full min-w-0 cursor-pointer items-center gap-1 rounded-lg text-left text-muted-foreground transition-colors outline-none hover:text-foreground has-[[data-status=error]]:text-destructive",
        className,
      )}
      {...props}
    >
      {children}
      <TraceIcon data-chevron>
        <ChevronDownIcon />
      </TraceIcon>
    </CollapsibleTrigger>
  )
}

function TraceCollapsibleContent({ className, children, ...props }: React.ComponentProps<typeof CollapsibleContent>) {
  return (
    <CollapsibleContent data-slot="trace-collapsible-content" className="min-w-0" {...props}>
      <div
        data-slot="trace-collapsible-content-inner"
        className={cn("mt-2 min-w-0 leading-relaxed wrap-break-word text-muted-foreground", className)}
      >
        {children}
      </div>
    </CollapsibleContent>
  )
}

export {
  Trace,
  TraceIcon,
  TraceLine,
  TraceSpark,
  TraceTitle,
  TraceDescription,
  TraceCollapsible,
  TraceCollapsibleTrigger,
  TraceCollapsibleContent,
}
