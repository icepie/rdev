/** `--dur-travel` and `--ease-out`. By the `id`, who turns the pages of a dialog ends it: see `SettingSheet`. */
const TRAVEL = { id: "grows", duration: 380, easing: "cubic-bezier(0.22, 1, 0.36, 1)" }
const HEIGHTS = ["height", "maxHeight", "gridTemplateRows"]

/** Something in it, or it itself, is on its way to another height already, as a part that folds out. */
const isMoving = (dialog: HTMLElement) =>
  dialog.getAnimations({ subtree: true }).some((way) => {
    if (way.id === TRAVEL.id || way.playState === "finished" || !(way.effect instanceof KeyframeEffect)) return false
    // One without an end, such as a level that goes up and down, leads nowhere.
    if (way.effect.getComputedTiming().iterations === Infinity) return false
    return way.effect.getKeyframes().some((frame) => HEIGHTS.some((height) => height in frame))
  })

/**
 * A dialog is as high as what is in it. When that becomes more or less, such as what was loaded in place of its
 * skeleton, the dialog goes to its new height instead of being there at once. `auto` to `auto` is no transition to CSS.
 * When it becomes another meanwhile, it turns to that from where it is.
 *
 * It does not where something else has changed it: the keyboard, the window, a finger that pulls it up (`pull-up.ts`), or
 * a drawer over it. That it may be less high than before, as with a long list now in it, is no such thing. Nor on a phone
 * with a field over a list (`data-tall`), which is as high as it can be from the start: iOS would bring the keyboard up
 * for a field that is still on its way.
 *
 * Called with the dialog in the page, answers with what ends it.
 */
export function growSmoothly(dialog: HTMLElement): () => void {
  const bodyOf = () => dialog.querySelector<HTMLElement>('[data-slot="dialog-body"]')
  const look = () => ({
    height: dialog.offsetHeight,
    width: dialog.offsetWidth,
    keyboard: parseFloat(getComputedStyle(dialog).getPropertyValue("--keyboard-inset")) || 0,
    window: innerHeight,
  })
  /** As it was seen last, or as it will be at the end of the way it is on. */
  let last: ReturnType<typeof look> | undefined
  /** The way of the dialog, and what holds its body meanwhile. */
  let ways: Animation[] = []
  /** A drawer is over it. */
  let wasUnder = false
  /** The frame in which it got there. */
  let arrived: CSSNumberish | null = null
  const watched = new WeakSet<Element>()

  const stop = () => {
    for (const way of ways) way.cancel()
    ways = []
  }

  /** How high it would be without the way it is on. */
  const heightAtRest = () => {
    const effects = ways.flatMap(({ effect }) => (effect instanceof KeyframeEffect ? [effect] : []))
    const frames = effects.map((effect) => effect.getKeyframes())
    for (const effect of effects) effect.setKeyframes(null)
    const height = dialog.offsetHeight
    effects.forEach((effect, i) => effect.setKeyframes(frames[i]!))
    return height
  }

  /** From this height to the one it has by itself. */
  const go = (from: number) => {
    stop()
    // The browser's own way, to the height of a drawer over it and back.
    for (const way of dialog.getAnimations())
      if (way instanceof CSSTransition && way.transitionProperty === "height") way.finish()
    last = look()
    const body = bodyOf()
    // They say when what is in it becomes another on the way.
    for (const part of body ? [body] : dialog.children) {
      if (watched.has(part)) continue
      watched.add(part)
      observer.observe(part)
    }
    // What is in it is laid out once, for the height at the end, and not for each on the way. Not by its `style`, which is
    // for who turns its pages. The greatest height is only for one that scrolls, or a page turned to would be cut off.
    // It is measured before the dialog sets off, and is less high then.
    const most = `${body?.offsetHeight}px`
    // Or has a list that does (`DialogScroll`): at its full length it would push the buttons under it out of the dialog, and
    // `pullUp` would take it for a short one.
    const list = body?.querySelector('[data-slot="dialog-scroll"]')
    const scrolls = [body, list].some((part) => part && part.scrollHeight > part.clientHeight)
    const held = scrolls && { maxHeight: [most, most] }
    // It may have been higher than it may be now, and would be cut to that at once.
    const isOver = from > parseFloat(getComputedStyle(dialog).maxHeight)
    // Its rows keep their height, and no scrollbar shows.
    const way = dialog.animate(
      {
        height: [`${from}px`, `${last.height}px`],
        ...(isOver && { maxHeight: [`${from}px`, `${from}px`] }),
        alignContent: ["start", "start"],
        overflowY: ["hidden", "hidden"],
      },
      TRAVEL,
    )
    ways = [way]
    if (body) ways.push(body.animate({ flexShrink: [0, 0], ...held }, TRAVEL))
    way.onfinish = () => {
      if (ways[0] !== way) return
      stop()
      arrived = document.timeline.currentTime
    }
    // By who turns the pages. It is told a moment later, and also of one that `stop` has ended, when the next may be
    // under way.
    way.oncancel = () => ways[0] === way && stop()
  }

  const observer = new ResizeObserver((entries) => {
    const isUnder = dialog.matches("[data-nested-drawer-open]")
    const isTurned = isUnder !== wasUnder
    wasUnder = isUnder
    if (ways.length > 0) {
      if (!isTurned) {
        // It is only on its way, or what moves in it is not there yet: that is seen at the end.
        if (entries.every(({ target }) => target === dialog) || isMoving(dialog)) return
        if (heightAtRest() === last?.height) return
      }
      return go(dialog.offsetHeight)
    }

    const from = last
    const now = (last = look())
    if (!from?.height || !now.height || Math.abs(from.height - now.height) < 2) return
    if (from.width !== now.width || from.keyboard !== now.keyboard || from.window !== now.window) return
    if (matchMedia("(prefers-reduced-motion: reduce)").matches) return
    if (dialog.style.height || isUnder || dialog.matches("[data-ending-style]")) return
    // What has moved while the dialog did is made up for now, or it would jump by all of that.
    if (arrived !== document.timeline.currentTime && isMoving(dialog)) return
    const body = bodyOf()
    if (body && (dialog.matches("[data-tall]") || body.querySelector("[data-tall]"))) return
    go(from.height)
  })
  observer.observe(dialog)
  return () => {
    observer.disconnect()
    stop()
  }
}
