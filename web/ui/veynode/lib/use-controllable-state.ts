import { useCallback, useInsertionEffect, useRef, useState } from "react"

/**
 * A value that is either controlled (`prop` given) or kept here (`defaultProp`), with one
 * setter for both. Replaces Radix's hook of the same name, so the design system needs no Radix.
 */
export function useControllableState<T>({
  prop,
  defaultProp,
  onChange,
}: {
  prop?: T | undefined
  defaultProp: T
  onChange?: ((value: T) => void) | undefined
}): [T, (value: T) => void] {
  const [own, setOwn] = useState(defaultProp)
  const controlled = prop !== undefined
  const value = controlled ? prop : own
  const change = useRef(onChange)
  // Before every layout effect, which may set the value already.
  useInsertionEffect(() => {
    change.current = onChange
  })
  const set = useCallback(
    (next: T) => {
      if (!controlled) setOwn(next)
      if (next !== value) change.current?.(next)
    },
    [controlled, value],
  )
  return [value, set]
}
