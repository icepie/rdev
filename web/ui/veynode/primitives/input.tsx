import * as React from "react"
import { Input as InputPrimitive } from "@base-ui/react/input"
import { cn } from "../lib/cn"

import { markByTab } from "../lib/by-tab"

function Input({ className, type, onKeyDown, onFocus, ...props }: React.ComponentProps<"input">) {
  return (
    <InputPrimitive
      type={type}
      data-slot="input"
      className={cn(
        "w-full min-w-0 border px-3 py-1 text-base transition-[color,box-shadow] outline-none file:inline-flex file:h-6 file:border-0 file:bg-transparent file:text-sm file:font-medium file:text-foreground placeholder:text-muted-foreground disabled:pointer-events-none disabled:cursor-not-allowed disabled:opacity-50 aria-invalid:border-destructive aria-invalid:ring-3 aria-invalid:ring-destructive/20 dark:aria-invalid:border-destructive/50 dark:aria-invalid:ring-destructive/40",
        className,
      )}
      onFocus={(event) => {
        markByTab(event.currentTarget)
        onFocus?.(event)
      }}
      onKeyDown={(event) => {
        // Return may only choose a word of an input method, which sends no form. Safari says so with the key code alone.
        if (event.key === "Enter" && (event.nativeEvent.isComposing || event.keyCode === 229)) event.preventDefault()
        onKeyDown?.(event)
      }}
      {...props}
    />
  )
}

export { Input }
