"use client"

import * as React from "react"
import { Drawer as DrawerPrimitive } from "@base-ui/react/drawer"
import { cn } from "../lib/cn"

import { awaitOwnKeyboard } from "../lib/own-keyboard"

/**
 * How high the drawers are. Base UI writes that on the drawer each time it is another, and what is reckoned from it is
 * read by the drawer alone. Handed down, all that is in the drawer would be styled again in each frame in which it grows:
 * with a thousand elements in it most of the frames were left out.
 */
const OWN_HEIGHTS = [
  "--rise", // of `lib/pull-up.ts`
  "--edge-room", // of a dialog's, which `--rise` makes smaller
  "--drawer-height",
  "--drawer-frontmost-height",
  "--drawer-content-height",
  "--stack-height",
  "--stack-peek-offset",
]
if (typeof CSS !== "undefined" && "registerProperty" in CSS)
  for (const name of OWN_HEIGHTS) {
    try {
      CSS.registerProperty({ name, syntax: "*", inherits: false })
    } catch {
      // It is there already.
    }
  }

/**
 * Base UI registers these as the first drawer opens, and the browser then styles the whole page again, between the tap
 * and the first picture of the menu. Here it happens with the code, exactly as there: a second time does nothing.
 */
if (typeof CSS !== "undefined" && "registerProperty" in CSS)
  for (const [name, syntax, initialValue] of [
    ["--drawer-swipe-movement-x", "<length>", "0px"],
    ["--drawer-swipe-movement-y", "<length>", "0px"],
    ["--drawer-snap-point-offset", "<length>", "0px"],
    ["--drawer-swipe-progress", "<number>", "0"],
    ["--drawer-swipe-strength", "<number>", "1"],
  ] as const) {
    try {
      CSS.registerProperty({ name, syntax, inherits: false, initialValue })
    } catch {
      // It is there already.
    }
  }

type DrawerContextProps = {
  modal: DrawerPrimitive.Root.Props["modal"]
}

const DrawerContext = React.createContext<DrawerContextProps | null>(null)

function useDrawer() {
  const context = React.useContext(DrawerContext)

  if (!context) {
    throw new Error("useDrawer must be used within a Drawer.")
  }

  return context
}

/** It comes from below, and is swiped away down there. */
function Drawer({ modal = true, ...props }: DrawerPrimitive.Root.Props) {
  const contextValue = React.useMemo(() => ({ modal }), [modal])

  return (
    <DrawerContext.Provider value={contextValue}>
      <DrawerPrimitive.Root data-slot="drawer" modal={modal} swipeDirection="down" {...props} />
    </DrawerContext.Provider>
  )
}

function DrawerOverlay({ className, ...props }: DrawerPrimitive.Backdrop.Props) {
  return (
    <DrawerPrimitive.Backdrop
      data-slot="drawer-overlay"
      data-drawer-overlay=""
      className={cn(
        "fixed inset-0 z-50 min-h-dvh bg-black/30 opacity-[calc(1-var(--drawer-swipe-progress))] transition-opacity duration-450 ease-[cubic-bezier(0.32,0.72,0,1)] select-none data-ending-style:pointer-events-none data-swiping:duration-0 supports-[-webkit-touch-callout:none]:absolute starting:opacity-0",
        className,
      )}
      {...props}
    />
  )
}

function DrawerSwipeHandle({ className, ...props }: React.ComponentProps<"div">) {
  return (
    <div
      data-slot="drawer-swipe-handle"
      aria-hidden="true"
      className={cn(
        "relative z-10 flex h-3 w-full shrink-0 cursor-grab items-end justify-center transition-opacity duration-200 group-data-nested-drawer-open/drawer-popup:opacity-0 group-data-nested-drawer-swiping/drawer-popup:opacity-100 after:block after:h-1 after:w-[58px] after:shrink-0 after:rounded-full after:bg-foreground/28 active:cursor-grabbing",
        className,
      )}
      {...props}
    />
  )
}

/** From the focus to the keyboard iOS takes about 260ms. A computer's keyboard brings up none: then it is not waited for. */
const KEYBOARD_COMES_MS = 350

const transitionsOf = (el: HTMLElement | null) =>
  (el?.getAnimations() ?? []).filter((way) => way instanceof CSSTransition)

/**
 * The way in starts with the first frame that can show it. The browser reckons it from when the drawer is laid out, and
 * by the time that is drawn most of it is over: the drawer would just be there. Until then it lies where it ends,
 * unseen: for a field below the screen that takes the focus meanwhile, iOS would pan the whole window.
 *
 * With such a field iOS draws next to nothing until the keyboard comes, which then takes the drawer up from where it
 * lies. That is its way in, and it only fades in there.
 */
function startInSight(drawer: HTMLElement, backdrop: HTMLElement | null) {
  const { style } = drawer.parentElement!
  const own = transitionsOf(drawer)
  const behind = transitionsOf(backdrop)
  for (const way of [...own, ...behind]) way.pause()
  for (const way of own) {
    // Not quite its end, there it would be over.
    if (way.transitionProperty === "transform") way.currentTime = Number(way.effect?.getComputedTiming().endTime) - 0.01
  }
  style.clipPath = "inset(100%)" // not `opacity`: @veynode/keyboard only moves what it can see

  const start = (ways: readonly CSSTransition[]) => {
    for (const way of ways) {
      if (way.playState !== "paused") continue
      way.currentTime = 0
      way.play()
    }
  }
  const keyboardIsUp = () => document.documentElement.hasAttribute("data-keyboard")
  const mayCome = CSS.supports("-webkit-touch-callout", "none") && !keyboardIsUp()
  const until = performance.now() + KEYBOARD_COMES_MS
  const show = () => {
    const comes = mayCome && keyboardIsUp()
    const typing = drawer.contains(document.activeElement) && document.activeElement!.matches("input, textarea")
    if (mayCome && !comes && typing && performance.now() < until) {
      next = requestAnimationFrame(show)
      return
    }
    style.clipPath = ""
    if (!comes) return start(own)
    for (const way of own) if (way.playState === "paused") way.finish()
    drawer.animate({ opacity: [0, 1] }, { duration: 200, easing: "ease-out" })
  }
  // The first is still before the drawer is drawn.
  let next = requestAnimationFrame(() => {
    next = requestAnimationFrame(() => {
      start(behind)
      show()
    })
  })
  return () => cancelAnimationFrame(next)
}

/**
 * The handle, and what a drawer sees to itself. It comes first in the drawer, so that its effects run before those of
 * what is in it, and before the drawer's own ref is there.
 *
 * Closing, the drawer goes from where it stands. The keyboard under it goes too, and would take it along: the drawer
 * would be behind it before anyone saw it leave.
 */
function DrawerHead({ open, backdrop }: { open: boolean; backdrop: React.RefObject<HTMLDivElement | null> }) {
  const handle = React.useRef<HTMLDivElement>(null)
  React.useLayoutEffect(() => {
    const drawer = handle.current!.parentElement!
    const stop = awaitOwnKeyboard(drawer)
    void drawer.offsetHeight // its way in is known from here on
    const hold = startInSight(drawer, backdrop.current)
    return () => {
      stop()
      hold()
    }
  }, [backdrop])
  React.useLayoutEffect(() => {
    if (open) return
    const { style } = handle.current!.parentElement!
    style.setProperty("--keyboard-inset", getComputedStyle(handle.current!).getPropertyValue("--keyboard-inset"))
    return () => void style.removeProperty("--keyboard-inset")
  }, [open])
  return <DrawerSwipeHandle ref={handle} />
}

/**
 * A drawer stays where it is while text in it is selected, as the drag may be after that text. One that starts beside the
 * field is not, and the name to be changed is selected from the start.
 */
function letGoOfText({ target }: React.TouchEvent) {
  const field = document.activeElement
  if (!(field instanceof HTMLInputElement || field instanceof HTMLTextAreaElement)) return
  const { selectionStart, selectionEnd } = field
  if (selectionStart !== selectionEnd && target !== field) field.setSelectionRange(selectionEnd, selectionEnd)
}

/** The drawer itself, with what is behind it. It goes into a portal. */
function DrawerPanel({ className, children, ...props }: Omit<DrawerPrimitive.Popup.Props, "render">) {
  const { modal } = useDrawer()
  const backdrop = React.useRef<HTMLDivElement>(null)

  return (
    <>
      {modal === true && <DrawerOverlay ref={backdrop} />}
      <DrawerPrimitive.Viewport
        data-slot="drawer-viewport"
        data-modal={modal}
        className="pointer-events-none fixed inset-0 z-50 select-none data-[modal=true]:pointer-events-auto"
      >
        <DrawerPrimitive.Popup
          render={({ children: inside, ...own }, { open }) => (
            <div {...own}>
              <DrawerHead open={open} backdrop={backdrop} />
              {inside}
            </div>
          )}
          data-slot="drawer-popup"
          data-popup=""
          data-keyboard-sheet=""
          onTouchMove={letGoOfText}
          className={cn(
            // Base.
            "group/drawer-popup pointer-events-auto fixed inset-x-0 bottom-0 z-50 m-(--drawer-inset,0px) flex h-(--drawer-content-height) max-h-(--drawer-content-max-height,none) min-h-0 origin-bottom transform-[translate3d(0,var(--translate-y,0px),0)_scale(var(--stack-scale))] flex-col rounded-3xl border border-popover bg-popover text-sm text-popover-foreground shadow-xl transition-[transform,height,opacity,filter,border-radius] duration-450 ease-[cubic-bezier(0.22,1,0.36,1)] will-change-transform outline-none select-none [--drawer-bleed-background:transparent] [--drawer-inset:--spacing(2)] [--drawer-stacked-shadow:0_-20px_25px_-5px_rgb(0_0_0/0.1),0_-8px_10px_-6px_rgb(0_0_0/0.1)] [interpolate-size:allow-keywords] dark:border-border",
            // Nested.
            "data-nested-drawer-open:h-(--stack-height) data-nested-drawer-open:overflow-hidden data-nested-drawer-open:shadow-(--drawer-stacked-shadow) data-nested-drawer-open:brightness-95",
            // Bleed.
            "after:pointer-events-none after:absolute after:inset-x-0 after:top-full after:h-(--bleed) after:bg-(--drawer-bleed-background,var(--color-popover))",
            // Sizing.
            "[--drawer-content-height:var(--drawer-height,auto)] [--drawer-content-max-height:calc(100dvh-6rem)]",
            // Stack.
            "[--bleed:3rem] [--peek:1rem] [--stack-height:var(--drawer-frontmost-height,var(--drawer-height,0px))] [--stack-peek-offset:max(0px,calc((var(--nested-drawers)-var(--stack-progress))*var(--peek)))] [--stack-progress:clamp(0,var(--drawer-swipe-progress),1)] [--stack-scale-base:max(0,calc(1-(var(--nested-drawers)*var(--stack-step))))] [--stack-scale:clamp(0,calc(var(--stack-scale-base)+(var(--stack-step)*var(--stack-progress))),1)] [--stack-shrink:calc(1-var(--stack-scale))] [--stack-step:0.05]",
            // Transitions. It sets off in its first frame, not in the one after `data-starting-style`: iOS stops the page for
            // 150ms as a field takes the focus, and pans the whole window to one that is still below the screen then.
            "[--closed-transform:translate3d(0,calc(100%+var(--drawer-inset,0px)+2px),0)] [--translate-y:calc(var(--drawer-swipe-movement-y)-var(--stack-peek-offset)-(var(--stack-shrink)*var(--stack-height)))] data-ending-style:transform-(--closed-transform) data-nested-drawer-swiping:duration-0 data-swiping:duration-0 starting:transform-(--closed-transform)",
            className,
          )}
          {...props}
        >
          <DrawerPrimitive.Content
            data-slot="drawer-content"
            className={cn(
              "flex min-h-0 flex-1 flex-col overflow-hidden overscroll-contain rounded-[inherit] transition-opacity duration-300 ease-[cubic-bezier(0.45,1.005,0,1.005)] select-text group-data-nested-drawer-open/drawer-popup:opacity-0 group-data-nested-drawer-swiping/drawer-popup:opacity-100 group-data-swiping/drawer-popup:select-none",
            )}
          >
            {children}
          </DrawerPrimitive.Content>
        </DrawerPrimitive.Popup>
      </DrawerPrimitive.Viewport>
    </>
  )
}

export { Drawer, DrawerPanel }
