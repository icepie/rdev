import { useEffect, useEffectEvent, useRef, useState } from "react"

/**
 * While something lies over the page that is not in the history, Back on Android puts it away instead of leaving the
 * page. Escape stays with whoever hears it now: it asks for the same there, and one would close two.
 */
export function useCloseRequest(open: boolean, onClose: () => void): void {
  const close = useEffectEvent(onClose)
  /** Each hears of it once. What stays open all the same, or has another step to go back, needs the next one. */
  const [asks, setAsks] = useState(0)
  useEffect(() => {
    if (!open || !("CloseWatcher" in window) || !matchMedia("(pointer: coarse)").matches) return
    const watcher = new CloseWatcher()
    const asked = () => {
      close()
      setAsks((count) => count + 1)
    }
    // An object, for each its own: a function without anything of the hook's in it is one for all to the compiler, and
    // the first to close took it from those that are still open.
    const key = { handleEvent: (e: KeyboardEvent) => void (e.key === "Escape" && e.preventDefault()) }
    watcher.addEventListener("close", asked)
    window.addEventListener("keydown", key)
    return () => {
      watcher.removeEventListener("close", asked)
      window.removeEventListener("keydown", key)
      watcher.destroy()
    }
  }, [open, asks])
}

type Root<Details> = {
  open?: boolean | undefined
  defaultOpen?: boolean | undefined
  onOpenChange?: ((open: boolean, details: Details) => void) | undefined
}

/** The same for the root of a menu, a popover or a dialog that keeps for itself whether it is open: what to give it. */
export function useBackCloses<Details extends { isCanceled: boolean }>(
  { open, defaultOpen = false, onOpenChange }: Root<Details>,
  isInHistory = false,
) {
  const actions = useRef<{ close: () => void; unmount: () => void }>(null)
  const [isOpen, setOpen] = useState(defaultOpen)
  useCloseRequest((open ?? isOpen) && !isInHistory, () => actions.current?.close())
  return {
    actionsRef: actions,
    onOpenChange: (to: boolean, details: Details) => {
      onOpenChange?.(to, details)
      if (!details.isCanceled) setOpen(to)
    },
  }
}
