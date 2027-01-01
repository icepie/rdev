import * as React from "react";
import { cn } from "../lib/utils";
import { CONTROL_HOVER_TRANSITION } from "./motion.js";

type SwitchProps = Omit<
  React.ComponentPropsWithoutRef<"button">,
  "onChange" | "role"
> & {
  checked: boolean;
  size?: "default" | "sm";
  onCheckedChange?: (checked: boolean) => void;
};

const Switch = React.forwardRef<HTMLButtonElement, SwitchProps>(
  (
    {
      checked,
      className,
      disabled,
      size = "sm",
      onCheckedChange,
      onClick,
      ...props
    },
    ref,
  ) => (
    <button
      {...props}
      ref={ref}
      type="button"
      role="switch"
      aria-checked={checked}
      disabled={disabled}
      data-state={checked ? "checked" : "unchecked"}
      className={cn(
        `peer inline-flex shrink-0 cursor-pointer items-center rounded-full border border-transparent p-0.5 ${CONTROL_HOVER_TRANSITION} outline-none focus-visible:ring-2 focus-visible:ring-ring/40 disabled:cursor-not-allowed disabled:opacity-50 data-[state=checked]:bg-primary data-[state=unchecked]:bg-[var(--surface-2)] data-[state=unchecked]:ring-1 data-[state=unchecked]:ring-border`,
        size === "default" && "h-6 w-10",
        size === "sm" && "h-5 w-8",
        className,
      )}
      onClick={(event) => {
        onClick?.(event);
        if (!event.defaultPrevented) {
          onCheckedChange?.(!checked);
        }
      }}
    >
      <span
        aria-hidden
        data-state={checked ? "checked" : "unchecked"}
        className={cn(
          "pointer-events-none block rounded-full bg-white shadow-xs ring-0 transition-transform data-[state=unchecked]:translate-x-0",
          size === "default" && "size-5 data-[state=checked]:translate-x-4",
          size === "sm" && "size-4 data-[state=checked]:translate-x-3",
        )}
      />
    </button>
  ),
);
Switch.displayName = "Switch";

export { Switch };
