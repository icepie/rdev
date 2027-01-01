import { cn } from "../lib/cn"
import { type CSSProperties, type ReactNode, type RefObject, useLayoutEffect, useRef } from "react"
import { createPortal } from "react-dom"

import { useMediaQuery } from "../hooks/use-mobile"
import { useSelected } from "../hooks/use-selected"
import { SelectionBar } from "./selection-bar"
import { toast } from "./toast"

type SelectedTextProps<What> = {
  /** What scrolls, with the text in it. This goes beside it, in what is as large. */
  box: RefObject<HTMLElement | null>
  /** What there is to know of a selection besides its words. Undefined: there is nothing to do with it. */
  read: (range: Range) => What | undefined
  /** Without it there is no conversation. */
  onAdd?: ((what: What, text: string) => void) | undefined
  /** Without it there is nowhere to ask on the side. */
  onAside?: ((what: What, text: string) => void) | undefined
  /** How much of its head and its foot something else covers, as lengths in CSS. */
  inset: Pick<CSSProperties, "top" | "bottom">
  /**
   * What gives its place to the bar while a finger selects, such as the composer: there it covers no text, and is always
   * at the same spot. Undefined: there is none.
   */
  seat?: (() => Element | null | undefined) | undefined
}

/** What can be done with the text that is selected in a box, over it. */
export function SelectedText<What>({ box, read, onAdd, onAside, inset, seat }: SelectedTextProps<What>) {
  const room = useRef<HTMLDivElement>(null)
  const selected = useSelected(box, room, read)
  const isTouched = useMediaQuery("(pointer: coarse)")
  const letGo = () => document.getSelection()?.removeAllRanges()
  const give = (to: typeof onAdd) =>
    to &&
    selected &&
    (() => {
      // First, or Safari takes the caret out of the field that gets the focus with it.
      letGo()
      to(selected.what, selected.text)
    })
  const place = selected && isTouched ? seat?.() : undefined
  // A :has() on the frame makes the browser revisit the whole transcript on each keystroke.
  useLayoutEffect(() => {
    if (!place) return
    place.setAttribute("data-selection-seat", "")
    return () => place.removeAttribute("data-selection-seat")
  }, [place])
  const bar = selected && (
    <SelectionBar
      at={selected.at}
      isSeated={Boolean(place)}
      onCopy={() => {
        if (document.execCommand("copy")) letGo()
        else toast.error("Could not copy")
      }}
      onAdd={give(onAdd)}
      onAside={give(onAside)}
    />
  )
  return (
    <div ref={room} className="pointer-events-none absolute inset-0 *:pointer-events-auto" style={inset}>
      {place ? createPortal(bar, place) : bar}
    </div>
  )
}

type SelectableProps<What> = Pick<SelectedTextProps<What>, "read" | "onAdd"> & {
  /** The classes of what scrolls. */
  className?: string | undefined
  /** How much of its foot something else covers, as a length in CSS. */
  inset: string
  /** What scrolls. */
  area?: RefObject<HTMLDivElement | null> | undefined
  children: ReactNode
}

/** A text to scroll through. What is selected in it can be copied, or go to the chat. */
export function Selectable<What>({ className, read, onAdd, inset, area, children }: SelectableProps<What>) {
  const own = useRef<HTMLDivElement>(null)
  const box = area ?? own
  return (
    <div className="relative flex min-h-0 flex-1 flex-col">
      {/* `relative`: what is only for a screen reader scrolls along, and does not make the page longer. */}
      {/* A press in it gives it the focus, so that keys and shortcuts are for it. */}
      <div ref={box} tabIndex={-1} className={cn("relative min-h-0 flex-1 overflow-y-auto outline-none", className)}>
        {children}
      </div>
      <SelectedText box={box} read={read} onAdd={onAdd} inset={{ bottom: inset }} />
    </div>
  )
}
