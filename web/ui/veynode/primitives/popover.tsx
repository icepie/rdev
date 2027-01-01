"use client"

import { Popover as PopoverPrimitive } from "@base-ui/react/popover"
import { cn } from "../lib/cn"

import { useBackCloses } from "../hooks/use-close-request"
import { ownSlot } from "../lib/own-slot"

function Popover({ ...props }: PopoverPrimitive.Root.Props) {
  return <PopoverPrimitive.Root data-slot="popover" {...props} {...useBackCloses(props)} />
}

function PopoverTrigger({ ...props }: PopoverPrimitive.Trigger.Props) {
  return <PopoverPrimitive.Trigger {...ownSlot("popover-trigger", props)} {...props} />
}

function PopoverContent({
  className,
  side = "bottom",
  sideOffset = 8,
  align = "center",
  alignOffset = 0,
  anchor,
  collisionAvoidance,
  sticky = false,
  ...props
}: PopoverPrimitive.Popup.Props &
  Pick<
    PopoverPrimitive.Positioner.Props,
    "align" | "alignOffset" | "anchor" | "collisionAvoidance" | "side" | "sideOffset" | "sticky"
  >) {
  return (
    <PopoverPrimitive.Portal>
      <PopoverPrimitive.Positioner
        side={side}
        sideOffset={sideOffset}
        align={align}
        alignOffset={alignOffset}
        anchor={anchor}
        {...(collisionAvoidance && { collisionAvoidance })}
        sticky={sticky}
        // A layer of its own: on a 1x screen Chrome forgets the round corners of the sheet under it.
        className="isolate z-50 backface-hidden"
      >
        <PopoverPrimitive.Popup
          data-slot="popover-content"
          className={cn(
            "z-50 w-80 origin-(--transform-origin) rounded-2xl bg-popover p-4 text-sm text-popover-foreground outline-hidden",
            className,
          )}
          {...props}
        />
      </PopoverPrimitive.Positioner>
    </PopoverPrimitive.Portal>
  )
}

export { Popover, PopoverTrigger, PopoverContent }
