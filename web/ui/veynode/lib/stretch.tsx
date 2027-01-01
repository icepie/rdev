import { flushSync } from "react-dom"
import {
  createContext,
  use,
  useCallback,
  type ReactNode,
  type RefObject,
  useLayoutEffect,
  useRef,
  useState,
} from "react"

/** So many lines are drawn together. */
export const LINES = 50
/** This far from what can be seen a stretch is drawn, so that a scroll shows it with its colours. */
const AHEAD = 800

/** The lines from `from` up to `to` in stretches: where each begins and ends. */
export const stretchesOf = (from: number, to: number): [from: number, to: number][] =>
  Array.from({ length: Math.ceil((to - from) / LINES) }, (_, i) => {
    const start = from + i * LINES
    return [start, Math.min(start + LINES, to)]
  })

type StretchProps = {
  /** Its lines as they are written. */
  text: string[]
  /** It begins what it is a part of, which is seen from there. */
  first: boolean
  /** Says something of its lines while they are one text. */
  far?: string | undefined
  /** The place of its first line in what it is a part of, for who looks for it there. */
  from?: number | undefined
  /** Draws its lines. */
  children: () => ReactNode
}

/**
 * Some lines of a long text. Thousands of them, each word in its colour, are more than a phone can keep. So away from the
 * view a stretch is one text without colours: as high and as wide, and to be found, selected and read out like the lines.
 */
export function Stretch({ text, first, far = "", from, children }: StretchProps) {
  const ref = useRef<HTMLDivElement>(null)
  const near = useNear(ref, first)
  return (
    <div ref={ref} data-slot="stretch" data-from={from} data-far={near ? undefined : far}>
      {/* The last break ends the last line, also when that is empty. */}
      {near ? children() : `${text.join("\n")}\n`}
    </div>
  )
}

type Watch = {
  observer: IntersectionObserver
  targets: Map<Element, (near: boolean) => void>
}
const watches = new WeakMap<Element, Watch>()

// Check position even when the panel around the stretch is still opening and clips it.
function isNear(element: Element, view: DOMRect): boolean {
  const { top, bottom } = element.getBoundingClientRect()
  return (bottom >= view.top - AHEAD && top <= view.bottom + AHEAD) || holdsSelection(element)
}

function watchFor(area: Element): Watch {
  const known = watches.get(area)
  if (known) return known
  const targets: Watch["targets"] = new Map()
  const observer = new IntersectionObserver(
    (entries) => {
      // On a page under another nothing has a place.
      if (area.clientHeight === 0) return
      const view = area.getBoundingClientRect()
      for (const { target } of entries) targets.get(target)?.(isNear(target, view))
    },
    { root: area, rootMargin: `${AHEAD}px 0px` },
  )
  const watch = { observer, targets }
  watches.set(area, watch)
  return watch
}

/** Whether it is in view or near it, in what it is scrolled in. `first`: what it counts as until it is there. */
function useNear(ref: RefObject<Element | null>, first: boolean): boolean {
  const [near, setNear] = useState(first)
  useLayoutEffect(() => {
    const element = ref.current!
    const area = scrollAreaOf(element)
    if (area.clientHeight !== 0) setNear(isNear(element, area.getBoundingClientRect()))
    const { observer, targets } = watchFor(area)
    targets.set(element, setNear)
    observer.observe(element)
    return () => {
      observer.unobserve(element)
      targets.delete(element)
      if (!targets.size) {
        observer.disconnect()
        watches.delete(area)
      }
    }
  }, [ref])
  return near
}

/** What it is scrolled in, up and down. */
export function scrollAreaOf(element: Element): Element {
  for (let up = element.parentElement; up; up = up.parentElement)
    if (/auto|scroll/.test(getComputedStyle(up).overflowY)) return up
  return document.documentElement
}

/** What is being copied would lose its place if it were drawn in another way. */
function holdsSelection(element: Element): boolean {
  const selection = getSelection()
  if (!selection || selection.isCollapsed) return false
  return selection.containsNode(element, true)
}

const RowRef = createContext<((el: HTMLElement | null) => void | (() => void)) | undefined>(undefined)

/** Observe the real row without adding a wrapper between it and its list. */
export const useDeferredRowRef = () => use(RowRef)

const waiting = new WeakMap<Element, (near: boolean) => void>()
let nearby: IntersectionObserver | undefined

/** Rows inside an existing list cannot own another scroll position. Keep a light,
 * same-height row until it comes close, then keep it while it has state to preserve. */
export function DeferredRow({
  index,
  active,
  selector,
  slot,
  path,
  buttonSlot,
  className,
  tabIndex,
  label,
  children,
}: {
  index: number
  active: boolean
  selector: string
  slot: string
  path?: string
  buttonSlot?: string
  className?: string
  tabIndex?: number | undefined
  label: ReactNode
  children: ReactNode
}) {
  const immediate = index < 24 || active
  const [ready, show] = useState<boolean | "kept">(immediate ? "kept" : false)
  const observe = useCallback(
    (target: HTMLElement | null) => {
      const el = target?.closest<HTMLElement>(`[data-slot="${slot}"]`)
      if (!el) return
      nearby ??= new IntersectionObserver(
        (entries) => {
          for (const entry of entries) waiting.get(entry.target)?.(entry.isIntersecting)
        },
        { rootMargin: "800px 0px", scrollMargin: "800px 0px" },
      )
      // A menu may live in a portal, and opening a diff may still be waiting for its text.
      // Only recycle rows the person has merely scrolled past.
      const stop = () => {
        nearby?.unobserve(el)
        waiting.delete(el)
        el.removeEventListener("focusin", stop)
        el.removeEventListener("click", stop, true)
        el.removeEventListener("contextmenu", stop, true)
      }
      if (ready) {
        el.addEventListener("focusin", stop)
        el.addEventListener("click", stop, true)
        el.addEventListener("contextmenu", stop, true)
      }
      waiting.set(el, (near) => {
        if (!near && (el.contains(document.activeElement) || holdsSelection(el))) return
        show(near)
      })
      nearby.observe(el)
      return stop
    },
    [ready, slot],
  )
  if (immediate && ready !== "kept") show("kept")
  if (ready || immediate) return <RowRef value={ready === "kept" ? undefined : observe}>{children}</RowRef>
  // A keyboard or a fast jump can reach the button before the observer does.
  const reveal = (button: HTMLButtonElement) => {
    const row = button.parentElement!
    const area = row.parentElement!
    const next = row.nextElementSibling
    flushSync(() => show(true))
    return (next ? next.previousElementSibling : area.lastElementChild)?.querySelector<HTMLElement>(selector)
  }
  return (
    <div data-slot={slot} data-path={path} ref={observe}>
      <button
        type="button"
        data-slot={buttonSlot}
        className={className}
        tabIndex={tabIndex}
        onFocus={({ currentTarget }) => {
          if (currentTarget.matches(":focus-visible")) reveal(currentTarget)?.focus()
        }}
        onClick={({ currentTarget }) => reveal(currentTarget)?.click()}
      >
        {label}
      </button>
    </div>
  )
}
