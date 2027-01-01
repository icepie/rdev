import { still } from "./signals"
import { duration, ease } from "./tokens"

const STRIPS = 13
/** It is cut at one speed, and slowly enough to be seen. */
const CUT_MS = 700
/** Above the slot, before it goes in. */
const GAP = 8

const curve = (points: readonly number[]) => `cubic-bezier(${points.join()})`
const div = (part: string, ...inside: Element[]) => {
  const one = document.createElement("div")
  one.dataset.part = part
  one.append(...inside)
  return one
}

/**
 * Something is deleted and nobody can bring it back: it goes through a shredder, as a pass did in iOS 6. For nothing that
 * can be undone. `what` is copied, so it may be hidden and leave the page; `from` is where it comes from. It lies over
 * the page and takes no press.
 */
export function shred(what: Element, from: DOMRect): void {
  if (still()) return
  const ticket = () => {
    const copy = what.cloneNode(true) as HTMLElement
    copy.hidden = false
    return div("ticket", copy)
  }
  const paper = ticket()
  const strips = Array.from({ length: STRIPS }, (_, i) => {
    const strip = ticket()
    const [left, right] = [(i * 100) / STRIPS, 100 - ((i + 1) * 100) / STRIPS]
    strip.style.clipPath = `inset(0 calc(${right}% + 1px) 0 calc(${left}% + 1px))`
    strip.style.transformOrigin = `${(left + 100 - right) / 2}% 50%`
    return strip
  })
  const machine = div("machine")
  const shredder = div("shredder", div("in", paper), div("out", ...strips), machine)
  shredder.dataset.slot = "shredder"
  shredder.inert = true
  document.body.append(shredder)

  const { left, top, width, height } = paper.getBoundingClientRect()
  const start = `${from.left + from.width / 2 - left - width / 2}px ${from.top + from.height / 2 - top - height / 2}px`
  const comes = duration.travel * 1000
  const fill = "both"
  machine.animate({ opacity: [0, 1], translate: ["0 14px", "0 0"] }, { duration: comes, easing: curve(ease.out), fill })
  paper.animate(
    { translate: [start, `0 ${-GAP}px`], opacity: [0, 1, 1] },
    { duration: comes, easing: curve(ease.morph), fill },
  )
  const cut = { delay: comes, duration: CUT_MS, fill: "forwards" } as const
  paper.animate({ translate: [`0 ${-GAP}px`, `0 ${height}px`] }, cut)
  machine.animate(
    { translate: ["0 0", "-0.7px 0.4px", "0.7px -0.4px", "0 0"] },
    { ...cut, duration: 78, iterations: 9 },
  )
  for (const [i, strip] of strips.entries()) {
    strip.animate({ translate: [`0 ${-height - GAP}px`, "0 0"] }, { ...cut, fill: "both" })
    const side = i - (STRIPS - 1) / 2
    // Not all alike, and the same each time.
    const own = ((i * 37) % 15) - 7
    strip.animate(
      { translate: ["0 0", `${side * 3.5}px 90px`], rotate: ["0deg", `${side * 2 + own}deg`], opacity: [1, 1, 0] },
      {
        ...{ delay: comes + CUT_MS + ((i * 53) % 110), duration: duration.detail * 1000 },
        ...{ easing: curve(ease.in), fill: "forwards" },
      },
    )
  }
  const goes = machine.animate(
    { opacity: [1, 0], translate: ["0 0", "0 14px"] },
    { delay: comes + CUT_MS + 450, duration: duration.popOut * 1000, easing: curve(ease.in), fill: "forwards" },
  )
  goes.onfinish = goes.oncancel = () => shredder.remove()
}
