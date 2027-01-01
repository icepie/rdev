/** The numbers behind the picture viewer: how large a picture is shown, how it gives under a finger, how it comes to rest. */

export type Point = { x: number; y: number }
export type Size = { width: number; height: number }
/** `scale`: 1 is the whole picture. `x`, `y`: its middle, from the middle of the stage. */
export type View = Point & { scale: number }

export const WHOLE: View = { scale: 1, x: 0, y: 0 }
/** A double tap goes this far in, or until a long picture fills the stage. */
const CLOSER = 3
/** How much of the way the picture goes with a finger that pulls it past its end, at first. As in iOS. */
const GIVE = 0.55
/** How fast a picture that was flung slows down, in ms. As a list does in iOS. */
const GLIDE_MS = 500
/** Px in a ms: a finger that was faster has flicked. */
const FLICK = 0.4

export const clamp = (value: number, least: number, most: number) => Math.min(Math.max(value, least), most)
export const mix = (from: number, to: number, part: number) => from + (to - from) * part

/** The whole picture, as large as it goes. `grow`: also past its own size. */
export function fitted(picture: Size, stage: Size, grow: boolean): Size {
  const scale = Math.min(stage.width / picture.width, stage.height / picture.height, grow ? Infinity : 1)
  return { width: picture.width * scale, height: picture.height * scale }
}

/** How far a double tap and how far two fingers go in. Fingers get as far as a pixel for each of the picture's. */
export function scalesOf(picture: Size, fit: Size, stage: Size): { double: number; most: number } {
  const across = stage.width / fit.width
  const down = stage.height / fit.height
  // One that is small on the stage does not fill it: it would be a few large squares.
  const double = Math.min(across, down) < 1.01 ? Math.max(CLOSER, across, down) : CLOSER
  return { double, most: Math.max(double, picture.width / fit.width) }
}

/** So many times as high as wide is a screenshot of a whole page, which is read. */
const LONG = 3
/** As wide as that is on a wide screen. */
const READING_PX = 960

/** The scale a picture is shown with at first: all of it, but a long one as wide as it can be read. */
export function homeOf(picture: Size, fit: Size, stage: Size, grow: boolean): number {
  if (picture.height < picture.width * LONG) return 1
  const scale = Math.min(stage.width, READING_PX, grow ? Infinity : picture.width) / fit.width
  return scale >= 1.5 ? scale : 1
}

/** How far the middle of the picture may be from the stage's, so that no edge comes in further than it has to. */
export function reachOf(fit: Size, stage: Size, scale: number): Point {
  return {
    x: Math.max(0, (fit.width * scale - stage.width) / 2),
    y: Math.max(0, (fit.height * scale - stage.height) / 2),
  }
}

/** What is shown of a pull past the end: less and less, and never more than `room`. */
export const give = (pull: number, room: number) => (pull * GIVE * room) / (room + GIVE * Math.abs(pull))
/** The pull that shows as this much. */
export const ungive = (shown: number, room: number) => {
  const part = clamp(shown, -room * 0.99, room * 0.99)
  return (part * room) / (GIVE * (room - Math.abs(part)))
}

/** The same for two fingers that go past the whole picture or past the most. */
export function giveScale(scale: number, most: number): number {
  if (scale < 1) return scale ** 0.6
  return scale > most ? most * (scale / most) ** 0.4 : scale
}
export function ungiveScale(shown: number, most: number): number {
  if (shown < 1) return shown ** (1 / 0.6)
  return shown > most ? most * (shown / most) ** (1 / 0.4) : shown
}

/** Another scale, with what was at `from` now at `to`. */
export function scaledAt(view: View, from: Point, to: Point, scale: number): View {
  const by = scale / view.scale
  return { scale, x: to.x - (from.x - view.x) * by, y: to.y - (from.y - view.y) * by }
}

/** The nearest view it may stay in. A scale that is not allowed goes back around `at`. */
export function restOf(view: View, at: Point, fit: Size, stage: Size, most: number): View {
  const scale = clamp(view.scale, 1, most)
  const { x, y } = scaledAt(view, at, at, scale)
  const reach = reachOf(fit, stage, scale)
  return { scale, x: clamp(x, -reach.x, reach.x), y: clamp(y, -reach.y, reach.y) }
}

/** Which way a drag of the row of pictures goes on when it is let go: 1 to the next, -1 to the one before, 0 back. */
export function turnOf(dragged: number, speed: number, width: number): -1 | 0 | 1 {
  if (dragged === 0) return 0
  const towards = Math.sign(dragged)
  const flicked = Math.abs(speed) > FLICK
  const goes = flicked ? Math.sign(speed) === towards : Math.abs(dragged) > width / 3
  return goes ? (towards < 0 ? 1 : -1) : 0
}

/** Whether a picture that was pulled up or down goes back to the page. */
export function leaves(pulled: number, speed: number, height: number): boolean {
  if (Math.abs(speed) > FLICK) return Math.sign(speed) === Math.sign(pulled)
  return Math.abs(pulled) > height / 6
}

/** A number on its way. `speed` is by the ms. */
export type Moving = { at: number; speed: number }

/** A spring without a swing, `ms` later. `pace`: the higher, the sooner it is there. */
export function sprung({ at, speed }: Moving, to: number, pace: number, ms: number): Moving {
  const off = at - to
  const push = speed + pace * off
  const left = Math.exp(-pace * ms)
  return { at: to + (off + push * ms) * left, speed: (speed - pace * push * ms) * left }
}

/** What was flung, `ms` later. */
export function glided({ at, speed }: Moving, ms: number): Moving {
  const left = Math.exp(-ms / GLIDE_MS)
  return { at: at + speed * GLIDE_MS * (1 - left), speed: speed * left }
}

type Sample = Point & { time: number }
/** Only the last bit of a drag says how fast it was. */
const RECENT_MS = 90

/** How fast a finger is, from where it was. */
export class Speedometer {
  #samples: Sample[] = []

  reset(): void {
    this.#samples = []
  }

  add(point: Point, time: number): void {
    this.#samples = [...this.#samples.filter((one) => time - one.time <= RECENT_MS), { ...point, time }]
  }

  /** One that lay still before it was lifted has no speed. */
  at(time: number): Point {
    const recent = this.#samples.filter((one) => time - one.time <= RECENT_MS)
    const first = recent[0]
    const last = recent.at(-1)
    if (!first || !last || last.time - first.time < 5) return { x: 0, y: 0 }
    const ms = time - first.time
    return { x: (last.x - first.x) / ms, y: (last.y - first.y) / ms }
  }
}

type Wheel = Pick<WheelEvent, "deltaX" | "deltaY" | "deltaMode"> & { wheelDeltaX?: number; wheelDeltaY?: number }

/** Whether this is a click of a mouse's wheel. A trackpad says three times its px, or some odd number. */
export function isNotch({ deltaX, deltaY, deltaMode, wheelDeltaX = 0, wheelDeltaY = 0 }: Wheel): boolean {
  if (deltaMode !== 0) return true
  const [delta, told] = deltaX === 0 ? [deltaY, wheelDeltaY] : [deltaX, wheelDeltaX]
  return (deltaX === 0 || deltaY === 0) && told !== 0 && told % 120 === 0 && told !== delta * -3
}

const NOTCH = { told: 120, px: 100, lines: 3 }
/** How many clicks of the wheel that was, to the right and down. */
export function notchesOf({ deltaX, deltaY, deltaMode, wheelDeltaX = 0, wheelDeltaY = 0 }: Wheel): Point {
  // A mouse on a Mac says few px for a click, but always 120.
  const of = (delta: number, told: number) =>
    clamp(told === 0 ? delta / (deltaMode === 0 ? NOTCH.px : NOTCH.lines) : -told / NOTCH.told, -5, 5)
  return { x: of(deltaX, wheelDeltaX), y: of(deltaY, wheelDeltaY) }
}

/** Of what is left of its way Chrome goes the same part in each ms when it glides to a snap point after a flick. */
const SNAP_RATE = -Math.log(0.92) / 16
/** It aims so many px past the point, not to creep at the end (`SnapFlingCurve` in Chromium). */
const SNAP_PAST = 11

type Place = { at: number; time: number }

/**
 * Whether these places, one for each frame, are on Chrome's way to `goal`: then the fingers are gone, which it does not
 * say. No finger slows down just like that for four frames. One that was on that way already (`goesOn`) only has to be
 * about there: a frame may come late.
 */
export function snapsTo(goal: number, places: readonly Place[], goesOn = false): boolean {
  const seen = places.slice(goesOn ? -2 : -4)
  if (seen.length < (goesOn ? 2 : 4)) return false
  return seen.slice(1).every(({ at, time }, i) => {
    const before = seen[i]!
    const towards = Math.sign(goal - before.at)
    const [was, is] = [before.at, at].map((one) => (goal - one) * towards + SNAP_PAST) as [number, number]
    const due = was * Math.exp(-SNAP_RATE * (time - before.time))
    const [step, dueStep] = [was - is, was - due]
    if (goesOn) return step > 0 && step >= dueStep * 0.3 - 3 && step <= dueStep * 2.2 + 3
    return step > 0 && Math.abs(step - dueStep) <= 0.75 + dueStep * 0.05
  })
}
