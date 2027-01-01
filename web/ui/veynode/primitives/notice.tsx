import * as React from "react"
import { cn } from "../lib/cn"

/** A line of news over or under what it is about, with what can be done about it at its end. `className` places it. */
export function Notice({ className, ...props }: React.ComponentProps<"div">) {
  return (
    <div role="status" data-slot="notice" className={cn("flex flex-none items-center gap-2", className)} {...props} />
  )
}
