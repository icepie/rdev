import { useEffect, useRef } from "react"

import { breathe } from "./signals"

/** For the button that sends what is written: it lights up the first time that this is enough, but not if it was at once. */
export function useBreath(isReady: boolean) {
  const button = useRef<HTMLButtonElement>(null)
  const waits = useRef(!isReady)
  useEffect(() => {
    if (!isReady || !waits.current) return
    waits.current = false
    if (button.current) breathe(button.current)
  }, [isReady])
  return button
}
