import { type RefObject, useEffect, useLayoutEffect, useRef, useState } from "react"

/** The box around what is selected, in the place it is shown in, and how high that place is. */
export type SelectedAt = { top: number; bottom: number; left: number; height: number }

type Selected<What> = { at: SelectedAt; text: string; what: What }

/** So many frames it has stood still before nobody looks any more: what scrolls may only be about to glide there. */
const STILL = 5

/**
 * What is selected in `box`, and where that is in `room`: once the mouse has let go of it, and for a finger at each
 * change. `read` says what there is to know of it besides its words; undefined: it does not count.
 */
export function useSelected<What>(
  box: RefObject<HTMLElement | null>,
  room: RefObject<HTMLElement | null>,
  read: (range: Range) => What | undefined,
): Selected<What> | undefined {
  const [selected, setSelected] = useState<Selected<What>>()
  const latest = useRef(read)
  useLayoutEffect(() => {
    latest.current = read
  })
  useEffect(() => {
    const element = box.current
    if (!element) return
    const listening = new AbortController()
    const { signal } = listening
    let isSelecting = false
    let frame = 0
    const tellSoon = () => {
      cancelAnimationFrame(frame)
      let before: SelectedAt | undefined
      let still = 0
      const look = () => {
        if (isSelecting) return
        const now = selectedIn(element, room.current, (range) => latest.current(range))
        const isThere = before !== undefined && now !== undefined && isSame(before, now.at)
        if (!isThere) setSelected(now)
        still = isThere ? still + 1 : 0
        before = now?.at
        if (now && still < STILL) frame = requestAnimationFrame(look)
      }
      frame = requestAnimationFrame(look)
    }
    const start = ({ pointerType }: PointerEvent) => {
      // Of a finger that drags the end of a selection iOS never says that it let go.
      if (pointerType !== "mouse") return
      isSelecting = true
      setSelected(undefined)
    }
    const end = () => {
      if (!isSelecting) return
      isSelecting = false
      tellSoon()
    }
    element.addEventListener("pointerdown", start, { signal })
    element.addEventListener("scroll", tellSoon, { signal, passive: true })
    for (const kind of ["pointerup", "pointercancel"]) document.addEventListener(kind, end, { signal })
    document.addEventListener("selectionchange", tellSoon, { signal })
    return () => {
      listening.abort()
      cancelAnimationFrame(frame)
    }
  }, [box, room])
  return selected
}

const isSame = (one: SelectedAt, other: SelectedAt) =>
  one.top === other.top && one.bottom === other.bottom && one.left === other.left && one.height === other.height

function selectedIn<What>(
  box: HTMLElement,
  room: HTMLElement | null,
  read: (range: Range) => What | undefined,
): Selected<What> | undefined {
  const selection = document.getSelection()
  if (!room || !selection || selection.isCollapsed) return undefined
  const range = selection.getRangeAt(0)
  const text = selection.toString()
  if (!box.contains(range.commonAncestorContainer) || !text.trim()) return undefined
  const what = read(range)
  if (what === undefined) return undefined
  const [around, { top, bottom, left }] = [room.getBoundingClientRect(), range.getBoundingClientRect()]
  const at = { top: top - around.top, bottom: bottom - around.top, left: left - around.left, height: around.height }
  return { at, text, what }
}
