import * as React from "react"

/**
 * The width in px from which pages are side by side. `--breakpoint-md` in styles/theme.css is the same (tested). It is
 * that of the smallest iPad held upright: another layout has its pages anew, which a turn of an iPad must not cost.
 */
export const MOBILE_BREAKPOINT = 744

/** The media query of a small screen. A page in a frame, which is as wide as its panel, has one of its own. */
export const SmallScreen = React.createContext(`(width < ${MOBILE_BREAKPOINT}px)`)

/** Whether the page is so now. In the build it never is. */
export function useMediaQuery(query: string): boolean {
  const subscribe = React.useCallback(
    (listener: () => void) => {
      const media = window.matchMedia(query)
      media.addEventListener("change", listener)
      return () => media.removeEventListener("change", listener)
    },
    [query],
  )
  return React.useSyncExternalStore(
    subscribe,
    () => window.matchMedia(query).matches,
    () => false,
  )
}

/**
 * Asks the media query itself, never `innerWidth`: Safari on a phone held sideways opens a page a
 * little narrower for a moment, and `innerWidth` is still that when the query's change is reported.
 */
export const useIsMobile = (): boolean => useMediaQuery(React.useContext(SmallScreen))

/** The same for what has two shapes: open, it keeps the one it has, also as a tablet is turned. */
export function useIsMobileOnceClosed(open: boolean): boolean {
  const now = useIsMobile()
  const [shape, setShape] = React.useState(now)
  if (!open && shape !== now) setShape(now)
  return open ? shape : now
}
