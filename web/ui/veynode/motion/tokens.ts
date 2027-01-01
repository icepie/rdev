import type { Transition } from "motion/react"

/**
 * The motion language's numbers for the JavaScript side, the twins of the CSS variables in
 * styles/motion.css (--ease-*, --dur-*). Motion is used only for what CSS cannot do well: layout
 * changes, things leaving (exit animations), gestures and springs that carry a finger's speed.
 * Everything else (tint, lift, glide, pop, detail) stays CSS.
 */
export const ease = {
  /** --ease-out: things arriving, opening, tinting. */
  out: [0.22, 1, 0.36, 1],
  /** --ease-in: only for things leaving. */
  in: [0.55, 0, 0.8, 0.4],
  /** --ease-spring: what goes a little too far and comes back. */
  spring: [0.34, 1.45, 0.64, 1],
  /** --ease-morph: the composer's curve, for shapes that rearrange. */
  morph: [0.32, 0.72, 0, 1],
} as const

export const duration = {
  press: 0.07,
  tint: 0.14,
  popOut: 0.14,
  pop: 0.22,
  glide: 0.26,
  travel: 0.38,
  detail: 0.48,
} as const

/** As far as a message goes that is sent in a narrow talk that fills the view, and as far as one goes across a whole page, in px. */
const NEAR = 120
const FAR = 800

/** In ms: what goes far takes longer than `least`, up to `travel`, or it would be there before the eye has followed it. */
export function wayMs(px: number, least: number): number {
  const far = Math.min(1, Math.max(0, (px - NEAR) / (FAR - NEAR)))
  return (least + (duration.travel - least) * far) * 1000
}

export const transitions = {
  /** A shape rearranging itself (the composer going from one row to two): 200ms. */
  morph: { type: "tween", duration: 0.2, ease: ease.morph },
  /** Things already on screen making room (messages pushed up by a new one). */
  settle: { type: "tween", duration: duration.glide, ease: ease.out },
  /** Leaving: faster than arriving, eased in. */
  leave: { type: "tween", duration: duration.popOut, ease: ease.in },
} satisfies Record<string, Transition>
