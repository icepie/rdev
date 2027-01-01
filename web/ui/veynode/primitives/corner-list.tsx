import type { ComponentProps } from "react"

import { cn } from "../lib/cn"

/** A card in the bottom corner of the window, for what goes on while the person does something else. */
export function CornerList({ className, ...props }: ComponentProps<"ul">) {
  return (
    <ul
      data-slot="corner-list"
      className={cn(
        "fixed right-4 bottom-[calc(16px+var(--stack-safe-bottom,env(safe-area-inset-bottom,0px)))] z-(--layer-toast)",
        // A phone has the composer and the foot of Files down there.
        "max-md:bottom-[calc(88px+var(--stack-safe-bottom,env(safe-area-inset-bottom,0px)))]",
        "max-h-[40vh] w-[min(22.5rem,calc(100vw-32px))] overflow-y-auto rounded-(--corner-bubble) p-1",
        "bg-popover text-sm leading-5 text-popover-foreground shadow-(--shadow-float)",
        className,
      )}
      {...props}
    />
  )
}
