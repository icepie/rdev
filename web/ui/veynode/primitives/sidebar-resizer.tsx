import * as React from "react"
import { cn } from "../lib/cn"

import { useSidebar } from "./sidebar"

/** How wide the sidebar may be, in px. `reserve`: what the window keeps for the page beside it, down to `min`. */
export const sidebarSize = { default: 256, min: 220, max: 420, reserve: 512 }
const { min, max, reserve } = sidebarSize

/** The value for `--sidebar-width`, kept to the room the window has. */
const sidebarWidth = (px: number, kept: number) => `min(${px}px, max(${min}px, 100vw - ${kept}px))`

/** The sidebar's own width transition, in ms. */
const GLIDE = 200

/**
 * The handle on a left sidebar's edge: drag to resize, drag far in to put the sidebar away
 * and out again to bring it back, double-click for the default width. The Tab key goes past it.
 * Goes inside a `<Sidebar>`. The width is drawn while dragging and reported once,
 * on release.
 */
function SidebarResizer({
  width,
  onWidthChange,
  reserve: kept = reserve,
  className,
  ...props
}: Omit<React.ComponentProps<"div">, "ref"> & {
  width: number
  onWidthChange: (width: number) => void
  /** What the window keeps for what is beside the sidebar, where that is more than `sidebarSize.reserve`. */
  reserve?: number | undefined
}) {
  const { open, setOpen } = useSidebar()
  const ref = React.useRef<HTMLDivElement>(null)
  const drag = React.useRef<{ x: number; width: number } | null>(null)
  const glideUntil = React.useRef(0)

  const wrapper = () => ref.current?.closest<HTMLElement>('[data-slot="sidebar-wrapper"]')
  const draw = React.useCallback(
    (value: number) => {
      const container = ref.current?.closest<HTMLElement>('[data-slot="sidebar-container"]')
      // The gap that keeps its room in the page. Each has the width as its own: nothing hands it down.
      const gap = container?.parentElement?.querySelector<HTMLElement>(':scope > [data-slot="sidebar-gap"]')
      for (const part of [container, gap]) part?.style.setProperty("--sidebar-width", sidebarWidth(value, kept))
    },
    [kept],
  )
  React.useLayoutEffect(() => draw(width), [draw, width])

  const fit = (value: number) => Math.round(Math.max(min, Math.min(max, window.innerWidth - kept, value)))
  const save = (value: number) => {
    draw(value)
    onWidthChange(value)
  }
  const wantedAt = (from: { x: number; width: number }, x: number) => from.width + x - from.x
  const foldsAt = (wanted: number) => wanted < min / 2

  return (
    <div
      ref={ref}
      role="separator"
      aria-orientation="vertical"
      aria-label="Resize sidebar"
      data-slot="sidebar-resizer"
      className={cn(
        "absolute inset-y-0 right-0 z-(--layer-divider) w-2 cursor-col-resize touch-none select-none pointer-coarse:w-4",
        "after:pointer-events-none after:absolute after:top-1/2 after:left-1/2 after:h-10 after:w-1 after:-translate-1/2 after:rounded-full after:bg-muted-foreground after:opacity-0 after:transition-[opacity,height] after:duration-150",
        "hover:after:h-14 hover:after:opacity-100 active:after:h-14 active:after:opacity-100",
        className,
      )}
      onPointerDown={(e) => {
        if (e.button !== 0) return
        // No text selection, and the focus stays where it is.
        e.preventDefault()
        e.currentTarget.setPointerCapture(e.pointerId)
        const shown = e.currentTarget.parentElement?.closest('[data-slot="sidebar-container"]')
        drag.current = { x: e.clientX, width: shown?.getBoundingClientRect().width ?? width }
        document.documentElement.style.cursor = "col-resize"
      }}
      onPointerMove={(e) => {
        if (!drag.current || e.clientX === drag.current.x) return
        const wanted = wantedAt(drag.current, e.clientX)
        const folds = foldsAt(wanted)
        if (folds === open) {
          setOpen(!folds)
          glideUntil.current = e.timeStamp + GLIDE
        }
        // It follows the pointer at once, except while it glides between folded and open.
        wrapper()?.toggleAttribute("data-resizing", e.timeStamp >= glideUntil.current)
        if (!folds) draw(fit(wanted))
      }}
      onPointerUp={(e) => {
        const from = drag.current
        drag.current = null
        if (!from || e.clientX === from.x) return
        const wanted = wantedAt(from, e.clientX)
        if (!foldsAt(wanted)) save(fit(wanted))
        // Put away, it comes back as wide as it was, not as the drag last drew it.
        else draw(width)
      }}
      onLostPointerCapture={() => {
        // Still dragging: the system took the pointer away.
        if (drag.current) draw(width)
        drag.current = null
        wrapper()?.removeAttribute("data-resizing")
        document.documentElement.style.cursor = ""
      }}
      onDoubleClick={() => {
        setOpen(true)
        save(sidebarSize.default)
      }}
      {...props}
    />
  )
}

export { SidebarResizer }
