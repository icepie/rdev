import { Slider as SliderPrimitive } from "@base-ui/react/slider"
import { cn } from "../lib/cn"

/** How much of something, from `min` to `max`, dragged sideways. Its name and value are above it. */
function Slider({ className, children, ...props }: SliderPrimitive.Root.Props<number>) {
  return (
    <SliderPrimitive.Root
      data-slot="slider"
      thumbAlignment="edge"
      className={cn("flex w-full flex-col gap-1", className)}
      {...props}
    >
      <div className="flex items-baseline gap-3">
        <SliderPrimitive.Label data-slot="slider-label">{children}</SliderPrimitive.Label>
        <SliderPrimitive.Value
          data-slot="slider-value"
          className="ml-auto text-xs font-normal text-muted-foreground tabular-nums"
        />
      </div>
      <SliderPrimitive.Control
        data-slot="slider-control"
        className="flex h-6 w-full cursor-pointer touch-none items-center select-none pointer-coarse:h-8"
        // A drawer it is in would go with the finger.
        data-base-ui-swipe-ignore=""
      >
        <SliderPrimitive.Track data-slot="slider-track" className="h-1.5 w-full rounded-full bg-foreground/15">
          <SliderPrimitive.Indicator data-slot="slider-indicator" className="rounded-full bg-primary" />
          <SliderPrimitive.Thumb
            data-slot="slider-thumb"
            className="size-4.5 rounded-full bg-white shadow-md outline-none has-focus-visible:ring-3 has-focus-visible:ring-ring/50 pointer-coarse:size-6"
          />
        </SliderPrimitive.Track>
      </SliderPrimitive.Control>
    </SliderPrimitive.Root>
  )
}

export { Slider }
