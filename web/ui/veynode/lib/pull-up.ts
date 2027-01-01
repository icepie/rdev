/** Slower than this, in px per ms, a sheet that is let go of rests where it is nearer to. */
const FLICK = 0.4

/** Where a sheet comes to rest that is let go of at this height. `speed`: in px per ms, upwards. */
export function restOf(height: number, speed: number, low: number, high: number): "low" | "high" {
  if (Math.abs(speed) >= FLICK) return speed > 0 ? "high" : "low"
  return height - low > high - height ? "high" : "low"
}

/**
 * Whose a finger is that sets off on a sheet, `by` px down: the sheet's, which it makes higher or lower, or that of what
 * is there already, which scrolls or takes the sheet away.
 */
export function pulls(by: { x: number; y: number }, isUp: boolean, isAtTop: boolean): boolean {
  if (Math.abs(by.x) >= Math.abs(by.y)) return false
  return isUp ? by.y > 0 && isAtTop : by.y < 0
}

/** Of the spring that takes it to rest: without a bounce, there in about 400ms. */
const STIFFNESS = 0.00026
const DAMPING = 2 * Math.sqrt(STIFFNESS)
/** What it may have left of its speed at its end, in px per ms: it goes some 5px past it and back. More would look loose. */
const LEFT_OVER = 0.25

/** A finger takes it this far past its ends at most, in px, and with more and more effort: not out of the screen. */
const GIVES = 14
const beyond = (by: number) => by / (1 + Math.abs(by) / GIVES)

const HANDLE = '[data-slot="drawer-swipe-handle"]'
const LIST = '[data-slot="dialog-scroll"]'

/**
 * A sheet with a long list opens as high as half the screen (`components.css`), and a finger that goes up on it, on the
 * list too, pulls it up to the screen's edges. There the list scrolls, and from its top a finger takes the sheet down
 * again. From half its height down it is swiped away, which is Base UI's. One whose whole list has room before the top of
 * the screen only gets higher: with a list a few pixels longer than half the screen, those few would turn its shape.
 *
 * `data-pulls`: there is more than half the screen shows. `data-up`: it is up, and with `data-floats` not at the edges,
 * as is decided when it is pulled up. `data-pulled`: a finger or the spring has its height, so no transition has; written
 * as a `style` it would be gone once the finger is, as Base UI puts back there what it found. `--rise`: how far it is on
 * its way, for its corners and edges. Called with the sheet in the page, answers with what ends it.
 */
export function pullUp(sheet: HTMLElement): () => void {
  const list = () => sheet.querySelector<HTMLElement>(LIST)
  const isUp = () => sheet.hasAttribute("data-up")
  const canPull = () => sheet.hasAttribute("data-pulls")
  const hasKeyboard = () => document.documentElement.hasAttribute("data-keyboard")

  /** While it is held or on its way. */
  let held: { low: number; high: number; height: number } | undefined
  let frame = 0
  let finger: { x: number; y: number; from: number; at: number; speed: number; isOurs?: boolean } | undefined

  const look = () => {
    if (held || isUp() || hasKeyboard()) return
    const rows = list()
    const isLong = rows !== null && getComputedStyle(sheet).getPropertyValue("--opens-half") !== ""
    sheet.toggleAttribute("data-pulls", isLong && rows.scrollHeight > rows.clientHeight + 1)
  }

  /** Past its ends it keeps its height and moves as a whole. */
  const draw = (to: number) => {
    const { low, high } = held!
    const height = Math.min(high, Math.max(low, to))
    held!.height = to
    sheet.style.translate = to === height ? "" : `0 ${height - to}px`
    sheet.style.height = sheet.style.maxHeight = `${height}px`
    if (!sheet.hasAttribute("data-floats"))
      sheet.style.setProperty("--rise", String((height - low) / (high - low || 1)))
  }
  /** Both heights, measured without what is written on it. */
  const hold = () => {
    cancelAnimationFrame(frame)
    if (held) return
    const wasUp = isUp()
    sheet.setAttribute("data-pulled", "")
    sheet.removeAttribute("data-up")
    const low = sheet.offsetHeight
    sheet.setAttribute("data-up", "")
    if (!wasUp) {
      sheet.setAttribute("data-floats", "")
      const rows = list()
      if (rows && rows.scrollHeight > rows.clientHeight + 1) sheet.removeAttribute("data-floats")
    }
    const high = sheet.offsetHeight
    held = { low, high, height: wasUp ? high : low }
    draw(held.height)
  }
  const rest = (up: boolean) => {
    held = undefined
    for (const name of ["height", "max-height", "translate", "--rise"]) sheet.style.removeProperty(name)
    sheet.toggleAttribute("data-up", up)
    void sheet.offsetHeight // it is there already: no transition to it
    sheet.removeAttribute("data-pulled")
    look()
  }
  /** `since`: when it was last drawn. */
  const letGo = (speed: number, since = performance.now(), to = restOf(held!.height, speed, held!.low, held!.high)) => {
    const target = held![to]
    if (matchMedia("(prefers-reduced-motion: reduce)").matches) return rest(to === "high")
    // As quick as it was, but hardly more than the spring can stop.
    const way = target - held!.height
    const most = Math.abs(way) * Math.sqrt(STIFFNESS) + LEFT_OVER
    let velocity = speed * way < 0 ? speed : Math.sign(way) * Math.min(Math.abs(speed), most)
    let before = since
    const step = (now: number) => {
      // In steps of 4ms at most, or a frame that comes late would throw it.
      for (let left = Math.min(64, Math.max(0, now - before)); left > 0; left -= 4) {
        const time = Math.min(4, left)
        velocity += ((target - held!.height) * STIFFNESS - velocity * DAMPING) * time
        held!.height += velocity * time
      }
      before = now
      if (Math.abs(target - held!.height) < 0.3 && Math.abs(velocity) < 0.02) return rest(to === "high")
      draw(held!.height)
      frame = requestAnimationFrame(step)
    }
    frame = requestAnimationFrame(step)
  }

  const onStart = (e: TouchEvent) => {
    const { target } = e
    const [touch, second] = e.touches
    // A second finger ends the pull, or the sheet would stand where it is.
    if (second && finger?.isOurs && held) letGo(0)
    finger = undefined
    if (!touch || second || !(target instanceof Node) || !sheet.contains(target)) return
    if (!canPull() || hasKeyboard()) return
    finger = { x: touch.clientX, y: touch.clientY, from: 0, at: e.timeStamp, speed: 0 }
    // Caught on its way.
    if (held) {
      cancelAnimationFrame(frame)
      finger.isOurs = true
      finger.from = held.height
    }
  }
  const onMove = (e: TouchEvent) => {
    const touch = e.touches[0]
    if (!finger || !touch) return
    if (finger.isOurs === undefined) {
      const by = { x: touch.clientX - finger.x, y: touch.clientY - finger.y }
      if (by.x === 0 && by.y === 0) return
      finger.isOurs = e.cancelable && pulls(by, isUp(), (list()?.scrollTop ?? 0) <= 0)
      if (finger.isOurs) {
        hold()
        // From here, and not from where it touched: the browser keeps the first few px to itself, and it would leap by them.
        finger.from = held!.height
        finger.y = touch.clientY
      }
    }
    if (!finger.isOurs || !held) return
    // Neither the list nor Base UI, which listens on the document, gets it.
    if (e.cancelable) e.preventDefault()
    e.stopPropagation()
    const { low, high, height: before } = held
    const wanted = finger.from + finger.y - touch.clientY
    const end = Math.min(high, Math.max(low, wanted))
    draw(end + beyond(wanted - end))
    const time = e.timeStamp - finger.at
    if (time > 0) finger.speed = 0.6 * ((held.height - before) / time) + 0.4 * finger.speed
    finger.at = e.timeStamp
  }
  const onEnd = (e: TouchEvent) => {
    const { isOurs, speed = 0, at = 0 } = finger ?? {}
    finger = undefined
    if (!isOurs || !held) return
    const layStill = e.timeStamp - at > 80
    if (layStill) letGo(0)
    else letGo(speed, at)
  }
  /** On the handle, as on iOS. */
  const onClick = (e: MouseEvent) => {
    if (!(e.target instanceof Element) || !e.target.closest(HANDLE) || !canPull() || held) return
    const to = isUp() ? "low" : "high"
    hold()
    letGo(0, undefined, to)
  }

  const sizes = new ResizeObserver(look)
  sizes.observe(sheet)
  /** What is loaded comes later, and so may the list itself. */
  const parts = new MutationObserver(look)
  parts.observe(sheet, { childList: true, subtree: true })
  look()
  // On the window, so before Base UI.
  const how = { capture: true, passive: false }
  addEventListener("touchstart", onStart, how)
  addEventListener("touchmove", onMove, how)
  addEventListener("touchend", onEnd, how)
  addEventListener("touchcancel", onEnd, how)
  sheet.addEventListener("click", onClick)
  return () => {
    cancelAnimationFrame(frame)
    sizes.disconnect()
    parts.disconnect()
    removeEventListener("touchstart", onStart, how)
    removeEventListener("touchmove", onMove, how)
    removeEventListener("touchend", onEnd, how)
    removeEventListener("touchcancel", onEnd, how)
    sheet.removeEventListener("click", onClick)
  }
}
