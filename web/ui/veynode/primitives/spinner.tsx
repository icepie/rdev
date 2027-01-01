import { cn } from "../lib/cn"
import { Loader2Icon } from "lucide-react"

/** The box turns, and not the drawing in it: an svg that turns has Chromium draw the page anew for each picture. */
function Spinner({ className, ...props }: React.ComponentProps<"span">) {
  return (
    <span
      data-slot="spinner"
      role="status"
      aria-label="Loading"
      className={cn("block size-4 animate-spin", className)}
      {...props}
    >
      <Loader2Icon className="size-full" />
    </span>
  )
}

export { Spinner }
