import * as React from "react"
import { cn } from "../lib/cn"

import { markByTab } from "../lib/by-tab"

function Textarea({ className, onFocus, ...props }: React.ComponentProps<"textarea">) {
  return (
    <textarea
      data-slot="textarea"
      className={cn(
        "flex field-sizing-content min-h-16 w-full resize-none border px-3 py-2 text-base transition-[color,box-shadow] outline-none placeholder:text-muted-foreground disabled:cursor-not-allowed disabled:opacity-50 aria-invalid:border-destructive aria-invalid:ring-3 aria-invalid:ring-destructive/20 dark:aria-invalid:border-destructive/50 dark:aria-invalid:ring-destructive/40",
        className,
      )}
      onFocus={(event) => {
        markByTab(event.currentTarget)
        onFocus?.(event)
      }}
      {...props}
    />
  )
}

export { Textarea }
