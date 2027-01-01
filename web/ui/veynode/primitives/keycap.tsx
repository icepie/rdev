import { Button as ButtonPrimitive } from "@base-ui/react/button"
import { cn } from "../lib/cn"

/** A key of a keyboard: it goes down under the finger, and one that is `held` stays there. */
function Keycap({ className, held, ...props }: ButtonPrimitive.Props & { held?: boolean }) {
  return (
    <ButtonPrimitive
      data-slot="keycap"
      data-held={held ? "" : undefined}
      className={cn(
        "inline-flex h-10 min-w-11 shrink-0 items-center justify-center px-2.5 text-sm font-medium whitespace-nowrap outline-none select-none disabled:pointer-events-none disabled:opacity-50 [&_svg]:pointer-events-none [&_svg]:size-4",
        className,
      )}
      {...props}
    />
  )
}

export { Keycap }
