import {
  clamp,
  fitted,
  give,
  giveScale,
  glided,
  homeOf,
  isNotch,
  leaves,
  mix,
  type Moving,
  notchesOf,
  type Point,
  reachOf,
  restOf,
  scaledAt,
  scalesOf,
  type Size,
  Speedometer,
  snapsTo,
  sprung,
  turnOf,
  ungive,
  ungiveScale,
  type View,
  WHOLE,
} from "./picture-math"

/** Between two pictures while they move, in px. */
const GAP = 20
/** Between the bar and what is read, in px. */
const BAR_GAP = 8
/** From here on a finger that is down drags; until then it may still tap. */
const SLOP = { touch: 8, mouse: 4 }
const TAP_MS = 400
/** For so long a tap may be the first of two. */
const DOUBLE_MS = 280
const DOUBLE_PX = 44
/** A tap this near the side turns to the next picture, up to an eighth of the stage. */
const SIDE_PX = 64
/** Pulled up or down as far as this, the page behind is all there; the bars are gone a little sooner. */
const GROUND_PX = 80
const BARS_PX = 50
/** How soon the springs are there, by the ms (see `sprung`). */
const PACE = { turn: 0.016, flick: 0.022, zoom: 0.018, bounce: 0.012, fly: 0.02 }
/** Px in a ms: slower than the one nobody sees that it moves, slower than the other it stops. */
const SEEN = 0.05
/** What is around a picture is this much larger by its borders, in px. */
const BORDERS = 3
const STILL = 0.02
/** A wheel or a pinch that says nothing for so long has ended. */
const WHEEL_REST_MS = 120
/**
 * No browser says whether fingers that lie still in a pinch are on the trackpad or gone. What they left too small or too
 * large stays for so long, or until the pointer moves, which takes one finger.
 */
const HOLD_MS = 500
/** Two fingers over a button that go so far turn to the next picture. */
const SWIPE_PX = 30
/** So long after the last bit of it a scroll is over. */
const SCROLL_REST_MS = 150
/** A scroll so long after the last wheel is the browser's own: the fingers are gone, and it settles. */
const LIFTED_MS = 60
/** How far a trackpad pulls a picture down, by the height of the stage. Let go past half of that, it goes back. */
const PULLS = 1 / 3
/** Pinched as small as this on a trackpad, the whole picture goes back to the page. */
const PINCHED_AWAY = 0.75
/** What a click of a mouse's wheel does: so much closer, or so far on in a long picture. */
const NOTCH = { closer: 1.25, px: 120 }
/** For so long it is said how large the picture is, once that has changed. */
const TELL_MS = 900
/** A mouse that lies still for so long has the buttons go. */
const IDLE_MS = 2500

/** One number that is set by a finger, or goes somewhere by itself. */
class Track implements Moving {
  at: number
  speed = 0
  #to: { goal: number; pace: number } | { least: number; most: number } | undefined

  constructor(
    at: number,
    /** As good as there. */
    private readonly near: number,
    private readonly still: boolean,
  ) {
    this.at = at
  }

  get moving(): boolean {
    return this.#to !== undefined
  }

  /** Where it will be, as far as that is known. */
  get goal(): number {
    return this.#to && "goal" in this.#to ? this.#to.goal : this.at
  }

  set(at: number): void {
    this.at = at
    this.speed = 0
    this.#to = undefined
  }

  spring(goal: number, pace: number, speed = this.speed): void {
    if (this.still) return this.set(goal)
    this.speed = speed
    this.#to = { goal, pace }
  }

  /** On with this speed until it runs out, also with less motion as in all that scrolls, and back from past either end. */
  fling(speed: number, least: number, most: number): void {
    this.speed = speed
    this.#to = { least, most }
  }

  step(ms: number): void {
    const to = this.#to
    if (!to) return
    if ("goal" in to) {
      const next = sprung(this, to.goal, to.pace, ms)
      if (Math.abs(next.at - to.goal) < this.near && Math.abs(next.speed) * 16 < this.near) return this.set(to.goal)
      this.at = next.at
      this.speed = next.speed
    } else if (this.at < to.least || this.at > to.most) {
      this.spring(clamp(this.at, to.least, to.most), PACE.bounce)
      this.step(ms)
    } else {
      const next = glided(this, ms)
      this.at = next.at
      this.speed = next.speed
      if (Math.abs(next.speed) < STILL) this.set(next.at)
    }
  }
}

/** Where a picture is on the page, from the middle of the stage. `part`: which of it is seen there, 0 to 1. */
type Spot = Point & Size & { radius: number; part: Point }

/**
 * What the fingers do now. `wait`: not known yet. `turn`: the row of pictures goes along. `pull`: up or down, off the
 * stage. `move`: a picture that is closer. `pinch`: two fingers. `rest`: what is left of a pinch, and does nothing.
 */
type Mode = "none" | "wait" | "turn" | "pull" | "move" | "pinch" | "rest"

export type StagePicture = { id: string; width?: number | undefined; height?: number | undefined }

export type StageOptions = {
  root: HTMLElement
  /** Has an `<img data-id>` for each picture near the one that is shown. */
  stage: HTMLElement
  /**
   * Over the pictures, with nothing in it to see: what two fingers on a trackpad scroll. The system does all of that, and
   * the pictures go where it is. No page is told when the fingers are lifted, so none can do as well by itself.
   */
  track: HTMLElement
  /** Over the top of the stage: what is read begins under it. */
  bar?: HTMLElement | null
  /** Says for a moment how large the picture is, against its own pixels. */
  scale: HTMLElement
  /** The picture on the page that this one comes from and goes back to. */
  thumbOf: (id: string) => HTMLImageElement | null | undefined
  onTurn: (id: string) => void
  onCloser: (closer: boolean) => void
  /** Nothing moves any more. */
  onRest?: () => void
  /** It has begun to leave, by a finger or a key. */
  onLeave: () => void
  /** It has left. */
  onGone: () => void
}

/**
 * The stage of the picture viewer: what fingers, a mouse and a trackpad do to it. It writes the pictures' styles
 * itself, once in a frame, and React draws nothing while something moves. Whatever moves can be taken hold of again.
 */
export class PictureStage {
  readonly #still = matchMedia("(prefers-reduced-motion: reduce)").matches
  /** A picture smaller than a phone fills it; on a wide screen it stays as large as it is. */
  readonly #grow = matchMedia("(pointer: coarse)").matches
  readonly #scale = new Track(1, 0.0005, this.#still)
  readonly #x = new Track(0, 0.2, this.#still)
  readonly #y = new Track(0, 0.2, this.#still)
  /** How far the row of pictures is to the side. */
  readonly #row = new Track(0, 0.2, this.#still)
  readonly #pull = new Track(0, 0.2, this.#still)
  /** 0 on the stage, 1 in its place on the page. */
  readonly #away = new Track(0, 0.001, this.#still)
  readonly #tracks = [this.#scale, this.#x, this.#y, this.#row, this.#pull, this.#away]

  #pictures: readonly StagePicture[] = []
  #images = new Map<string, HTMLImageElement>()
  #id: string
  /** The one that was shown before keeps its view until it is out of sight. */
  #before: { id: string; view: View } | undefined
  #room: Size & { middle: Point; bar: number } = { width: 1, height: 1, middle: { x: 0, y: 0 }, bar: 0 }
  #spot: Spot | undefined
  #hidden: HTMLElement | undefined
  #leaving = false
  #carried = false
  #closer = false
  /** The picture that is where it is at first. Before its size is known that cannot be said. */
  #placed: string | undefined
  /**
   * How much larger than `fitted` each picture is laid out, and not only scaled: Safari draws it as sharp as that and no
   * sharper. It changes only while the picture lies still.
   */
  readonly #sharp = new Map<string, number>()
  /** The scale it was last drawn with. */
  #told: number | undefined
  #telling: ReturnType<typeof setTimeout> | undefined
  #idle: ReturnType<typeof setTimeout> | undefined
  /** The one before is shown in the place of this one. */
  #compares = false

  #pointers = new Map<number, Point>()
  #mode: Mode = "none"
  /** Where the fingers and the picture were when what they do now began. */
  #from = { point: { x: 0, y: 0 }, spread: 1, view: WHOLE, row: 0, pull: 0, time: 0 }
  /** A picture that is closer also turns the row, when the drag began at its edge. */
  #turns = false
  #caught = false
  readonly #meter = new Speedometer()
  #tap: { point: Point; timer: ReturnType<typeof setTimeout> } | undefined
  /** What a wheel or a pinch on a trackpad does now, until it is quiet. `whole`: all of the picture was seen before. */
  #wheel: { kind: "pinch"; at: Point; whole: boolean } | { kind: "notch" } | undefined
  #wheelEnd: ReturnType<typeof setTimeout> | undefined
  #scrolls: ReturnType<typeof setTimeout> | undefined
  /**
   * How far the pictures are behind the track. Browsers settle in a jerk of 0.15 s: the track then counts as there at once,
   * and this runs out as softly as after a finger. What fingers scroll meanwhile is followed as ever.
   */
  readonly #lag = { row: new Track(0, 0.2, this.#still), pull: new Track(0, 0.2, this.#still) }
  /**
   * Where the track was last, and how far down its page was pulled. `goal`, `returns`: while it settles it counts as there,
   * at that page or no longer pulled.
   * `speed`: by the ms, how fast the pictures went with it.
   */
  #scrolled = {
    left: 0,
    pull: 0,
    at: 0,
    goal: undefined as number | undefined,
    returns: false,
    speed: { row: 0, pull: 0 },
  }
  #wheeled = 0
  #swipe = { time: 0, by: 0, turned: false }
  /** A picture and its page, as the track was laid last. */
  #laid = { id: "", index: -1 }
  /** Its last frames. */
  #places: { left: number; pull: number; time: number }[] = []
  /** A pinch is quiet, with the picture where it cannot stay. */
  #holds = false
  #pinched = 1

  #frame = 0
  #drawn = 0
  readonly #stop = new AbortController()

  constructor(
    id: string,
    private readonly options: StageOptions,
  ) {
    this.#id = id
    const { stage, root } = options
    // Before the track is laid: with no width it would stop at another picture.
    this.#measure()
    const on = <E extends Event>(name: string, run: (event: E) => void) =>
      stage.addEventListener(name, run as (event: Event) => void, { signal: this.#stop.signal, passive: false })
    on("pointerdown", this.#onDown)
    on("pointermove", this.#onMove)
    on("pointerup", (event: PointerEvent) => this.#onUp(event, true))
    on("pointercancel", (event: PointerEvent) => this.#onUp(event, false))
    options.track.style.gap = `${GAP}px`
    options.track.addEventListener("scroll", this.#onScroll, { signal: this.#stop.signal, capture: true })
    // The browser's menu is for the picture below.
    root.addEventListener(
      "pointerdown",
      ({ button, ctrlKey }) => {
        if (button !== 2 && !ctrlKey) return
        options.track.style.pointerEvents = "none"
        setTimeout(() => options.track.style.removeProperty("pointer-events"), 300)
      },
      { signal: this.#stop.signal, capture: true },
    )
    // Also over the buttons.
    root.addEventListener("wheel", this.#onWheel, { signal: this.#stop.signal, passive: false })
    if (matchMedia("(hover: hover) and (pointer: fine)").matches) {
      const awake = { signal: this.#stop.signal }
      // A page that changes under a mouse that lies still tells of a move by nothing.
      root.addEventListener("pointermove", (e) => (e.movementX !== 0 || e.movementY !== 0) && this.#wake(), awake)
      root.addEventListener("pointerdown", this.#wake, awake)
      root.addEventListener("focusin", this.#wake, awake)
      this.#wake()
    }
    // A long press opens the browser's menu for the picture and takes the finger. A mouse keeps that menu.
    on("contextmenu", (event) => this.#pointers.size > 0 && this.#grow && event.preventDefault())
    // Safari on a Mac: two fingers on the trackpad. On a phone they are pointers.
    // Also over the buttons: it would zoom the page there.
    const onAll = (name: string, run: (event: GestureEvent) => void) =>
      root.addEventListener(name, run as (event: Event) => void, { signal: this.#stop.signal, passive: false })
    onAll("gesturestart", (event) => {
      event.preventDefault()
      this.#pinched = 1
    })
    onAll("gesturechange", (event) => {
      event.preventDefault()
      if (this.#pointers.size > 0 || root.dataset.marking !== undefined) return
      this.#pinch(event.scale / this.#pinched, this.#pointOf(event))
      this.#pinched = event.scale
    })
    onAll("gestureend", (event) => {
      event.preventDefault()
      if (this.#wheel?.kind === "pinch") this.#endWheel()
    })
    root.addEventListener(
      "pointermove",
      (e) => this.#holds && (e.movementX !== 0 || e.movementY !== 0) && this.#endWheel(),
      { signal: this.#stop.signal },
    )
    const observer = new ResizeObserver(() => this.#resize())
    observer.observe(stage)
    this.#stop.signal.addEventListener("abort", () => observer.disconnect())
    root.focus({ preventScroll: true })
  }

  dispose(): void {
    this.#stop.abort()
    cancelAnimationFrame(this.#frame)
    clearTimeout(this.#tap?.timer)
    clearTimeout(this.#wheelEnd)
    clearTimeout(this.#scrolls)
    clearTimeout(this.#telling)
    clearTimeout(this.#idle)
    this.#hide(undefined)
  }

  /** The pictures there are, once those near the one that is shown are in the stage. */
  update(pictures: readonly StagePicture[]): void {
    this.#pictures = pictures
    this.#images = new Map(
      [...this.options.stage.querySelectorAll<HTMLImageElement>("img[data-id]")].map((img) => [img.dataset.id!, img]),
    )
    if (this.#placed !== this.#id && !this.#leaving && this.#sizeOf(this.#id)) this.#place()
    this.#paint()
    // Pictures that came in front move the pages, also while they are scrolled. One that is only turned to does not: to
    // write where the track is then would throw it back.
    const { id, index } = this.#laid
    if (this.#frame === 0 || pictures[index]?.id !== id) this.#layTrack()
  }

  /** From its place on the page, when it is in sight. */
  open(): void {
    this.#leaving = false
    this.#carried = false
    delete this.options.root.dataset.carried
    this.#measure()
    for (const track of [this.#row, this.#pull, this.#away]) track.set(0)
    this.#place()
    this.#spot = this.#fitOf(this.#id) && this.#spotOf(this.#id)
    this.#hide(this.#id)
    if (this.#spot) {
      this.#away.set(1)
      this.#away.spring(0, PACE.fly)
    }
    this.#layTrack()
    this.#run()
  }

  /**
   * Back to its place, or off the stage when that is out of sight. `carried`: a copy goes on from where the picture is,
   * so that it stays there and is gone.
   */
  leave(carried = false): void {
    if (this.#leaving) return
    this.#leaving = true
    this.#carried = carried
    if (carried) this.options.root.dataset.carried = ""
    this.#pointers.clear()
    this.#mode = "none"
    this.#compares = false
    this.#dropWheel()
    clearTimeout(this.#tap?.timer)
    for (const track of [this.#scale, this.#x, this.#y]) track.set(track.at)
    this.#row.spring(0, PACE.turn)
    if (carried) {
      this.#hide(undefined)
      this.#spot = undefined
      this.#away.spring(1, PACE.fly)
      return this.#run()
    }
    this.#spot = this.#fitOf(this.#id) && this.#spotOf(this.#id)
    const pulled = this.#pull.at
    // On with the speed of the finger, for a little, or right off the stage.
    const { height } = this.#room
    const off = this.#scale.at > 1.01 ? height : (height + (this.#fitOf(this.#id)?.height ?? 0)) / 2
    this.#pull.spring(this.#spot || pulled === 0 ? pulled + this.#pull.speed * 50 : Math.sign(pulled) * off, PACE.fly)
    this.#away.spring(1, PACE.fly)
    this.#run()
  }

  /** To the next picture or the one before. */
  turn(step: -1 | 1, how: "slide" | "at once" = "slide", speed = 0): void {
    const next = this.#beside(step)
    if (!next || this.#leaving) return
    this.#dropWheel()
    const width = this.#room.width + GAP
    this.#before = { id: this.#id, view: this.#view }
    this.#id = next.id
    this.#compares = false
    this.#place()
    this.#row.set(clamp(this.#row.at + step * width, -width, width))
    if (how === "slide") this.#row.spring(0, PACE.turn, speed)
    else this.#row.set(0)
    this.#hide(next.id)
    this.options.onTurn(next.id)
    this.#run()
  }

  /** In to `at`, or back to how it was at first. */
  zoom(at: Point = { x: 0, y: 0 }): void {
    const scales = this.#scales
    if (!scales || this.#leaving) return
    this.#dropWheel()
    const { scale } = this.#view
    const { home, double } = scales
    const out = scale > home * 1.01 || scale < home * 0.99
    this.#scaleTo(out ? home : home > 1 ? home * 2 : double, at)
  }

  zoomBy(factor: number): void {
    this.#dropWheel()
    this.#scaleTo(this.#scale.goal * factor)
  }

  /** A px for each of the picture's. */
  zoomToOwn(): void {
    const size = this.#sizeOf(this.#id)
    const fit = this.#fitOf(this.#id)
    this.#dropWheel()
    if (size && fit) this.#scaleTo(size.width / fit.width)
  }

  /** Down in a picture that is higher than the stage, by so many px or most of the stage. */
  read(by: number | "page" | "page back"): void {
    const reach = this.#reach(this.#scale.goal).y
    if (this.#leaving || reach === 0) return
    this.#dropWheel()
    const page = this.#room.height * 0.85
    const px = by === "page" ? page : by === "page back" ? -page : by
    this.#y.spring(clamp(this.#y.goal - px, -reach, reach), PACE.zoom)
    this.#run()
  }

  /** Stays where it is about to be. */
  halt(): void {
    if (this.#leaving) return
    this.#dropWheel()
    for (const track of this.#tracks) track.set(track.goal)
    this.#before = undefined
    this.#layTrack()
    this.#run()
  }

  /** Has the picture before this one in its place, as close and at the same spot. */
  compare(on: boolean): void {
    if (this.#leaving) return
    this.#compares = on
    this.#run()
  }

  /** Where the picture is in the stage, in px. */
  where(): (Point & Size) | undefined {
    const fit = this.#fitOf(this.#id)
    if (!fit) return undefined
    const { scale, x, y } = this.#view
    const [width, height] = [fit.width * scale, fit.height * scale]
    return { x: (this.#room.width - width) / 2 + x, y: (this.#room.height - height) / 2 + y, width, height }
  }

  #scaleTo(scale: number, at: Point = { x: 0, y: 0 }): void {
    const scales = this.#scales
    if (!scales || this.#leaving) return
    this.#go(this.#restOf(scaledAt(this.#view, at, at, clamp(scale, 1, scales.most)), at))
  }

  // What there is

  get #index(): number {
    return this.#pictures.findIndex(({ id }) => id === this.#id)
  }

  #beside(step: number): StagePicture | undefined {
    const index = this.#index
    return index < 0 ? undefined : this.#pictures[index + step]
  }

  get #view(): View {
    return { scale: this.#scale.at, x: this.#x.at, y: this.#y.at }
  }

  #sizeOf(id: string): Size | undefined {
    const known = this.#pictures.find((picture) => picture.id === id)
    if (known?.width && known.height) return { width: known.width, height: known.height }
    const img = this.#images.get(id)
    return img && img.naturalWidth > 0 ? { width: img.naturalWidth, height: img.naturalHeight } : undefined
  }

  #fitOf(id: string): Size | undefined {
    const size = this.#sizeOf(id)
    return size && fitted(size, this.#room, this.#grow)
  }

  get #scales() {
    const size = this.#sizeOf(this.#id)
    if (!size) return undefined
    const fit = fitted(size, this.#room, this.#grow)
    const home = homeOf(size, fit, this.#room, this.#grow)
    const { double, most } = scalesOf(size, fit, this.#room)
    // One that is read can be brought closer from there.
    return { home, double, most: Math.max(most, home > 1 ? home * 2 : 1) }
  }

  /** How a picture is at first: all of it, or the top of a long one. */
  #homeOf(id: string): View {
    const size = this.#sizeOf(id)
    if (!size) return WHOLE
    const fit = fitted(size, this.#room, this.#grow)
    const scale = homeOf(size, fit, this.#room, this.#grow)
    return { scale, x: 0, y: reachOf(fit, this.#roomOf(id, scale), scale).y }
  }

  /** Laid out for this scale, as far as the picture has the pixels for it. */
  #sharpen(id: string, scale: number): void {
    const size = this.#sizeOf(id)
    const fit = this.#fitOf(id)
    if (size && fit) this.#sharp.set(id, Math.max(1, Math.min(scale, size.width / fit.width / devicePixelRatio)))
  }

  #place(): void {
    this.#placed = this.#sizeOf(this.#id) && this.#id
    this.#told = undefined
    this.#show(this.#homeOf(this.#id))
    this.#sharpen(this.#id, this.#scale.at)
  }

  /** Closer than at first. */
  get #isCloser(): boolean {
    return this.#scale.at > (this.#scales?.home ?? 1) * 1.01
  }

  /** It is read, and not looked at from close by: what is done past its ends is done to all of it. */
  get #isRead(): boolean {
    return (this.#scales?.home ?? 1) > 1 && !this.#isCloser
  }

  /** What is read goes on until its ends are clear of the bars. */
  #roomOf(id: string, scale: number): Size {
    const size = this.#sizeOf(id)
    const { width, height, bar } = this.#room
    if (!size) return this.#room
    const fit = fitted(size, this.#room, this.#grow)
    const isLong = homeOf(size, fit, this.#room, this.#grow) > 1 && fit.height * scale > height
    return { width, height: isLong ? height - 2 * bar : height }
  }

  #reach(scale = this.#scale.at): Point {
    const fit = this.#fitOf(this.#id)
    return fit ? reachOf(fit, this.#roomOf(this.#id, scale), scale) : { x: 0, y: 0 }
  }

  #restOf(view: View, at: Point): View {
    const fit = this.#fitOf(this.#id)
    const most = this.#scales?.most ?? 1
    return fit ? restOf(view, at, fit, this.#roomOf(this.#id, clamp(view.scale, 1, most)), most) : WHOLE
  }

  #pointOf({ clientX, clientY }: { clientX: number; clientY: number }): Point {
    return { x: clientX - this.#room.middle.x, y: clientY - this.#room.middle.y }
  }

  #measure(): void {
    const box = this.options.stage.getBoundingClientRect()
    const button = this.options.bar?.querySelector("button")?.getBoundingClientRect()
    this.#room = {
      bar: button ? Math.max(0, button.bottom + BAR_GAP - box.top) : 0,
      width: Math.max(1, box.width),
      height: Math.max(1, box.height),
      middle: { x: box.left + box.width / 2, y: box.top + box.height / 2 },
    }
  }

  /** The phone was turned, or the window has another size: as close as before, and at the same place in the picture. */
  #resize(): void {
    const { width, height } = this.#room
    const before = this.#fitOf(this.#id)
    const { home } = this.#scales ?? { home: 1 }
    const { scale, x, y } = { scale: this.#scale.goal, x: this.#x.goal, y: this.#y.goal }
    const isAtTop = this.#isRead && y >= this.#reach().y - 1
    this.#measure()
    if (this.#leaving || (width === this.#room.width && height === this.#room.height)) return
    this.#pointers.clear()
    this.#mode = "none"
    this.#dropWheel()
    this.#place()
    const fit = this.#fitOf(this.#id)
    if (before && fit && !isAtTop) {
      const to = (scale / home) * (this.#scales?.home ?? 1)
      const part = { x: x / (before.width * scale), y: y / (before.height * scale) }
      const there = { scale: to, x: part.x * fit.width * to, y: part.y * fit.height * to }
      this.#show(this.#restOf(there, { x: 0, y: 0 }))
    }
    this.#row.set(0)
    this.#pull.set(0)
    // At once: the browser has snapped anew, and that is no scroll of the person.
    this.#layTrack()
    this.#run()
  }

  #spotOf(id: string): Spot | undefined {
    const thumb = this.options.thumbOf(id)
    const box = thumb?.getBoundingClientRect()
    if (!thumb || !box || box.width === 0 || box.height === 0) return undefined
    if (box.bottom <= 0 || box.right <= 0 || box.top >= innerHeight || box.left >= innerWidth) return undefined
    const { x, y } = this.#pointOf({ clientX: box.left + box.width / 2, clientY: box.top + box.height / 2 })
    const { objectFit, objectPosition } = getComputedStyle(thumb)
    const [left = 0.5, top = 0.5] = objectPosition.split(" ").map((one) => Number.parseFloat(one) / 100)
    const spot = { x, y, width: box.width, height: box.height, radius: cornerOf(thumb, box), part: { x: left, y: top } }
    const { naturalWidth, naturalHeight } = thumb
    if (objectFit !== "contain" || naturalWidth === 0 || naturalHeight === 0) return spot
    // All of it is seen, with a border of nothing where its place has another shape.
    const scale = Math.min(box.width / naturalWidth, box.height / naturalHeight)
    return { ...spot, width: naturalWidth * scale, height: naturalHeight * scale }
  }

  /** What is on the stage is not on the page as well. */
  #hide(id: string | undefined): void {
    this.#hidden?.style.removeProperty("visibility")
    this.#hidden = (id !== undefined && this.options.thumbOf(id)) || undefined
    this.#hidden?.style.setProperty("visibility", "hidden")
  }

  // Fingers

  readonly #onDown = (event: PointerEvent): void => {
    if (event.button !== 0 || event.ctrlKey || this.#leaving || this.#away.at > 0.05 || this.#pointers.size >= 2) return
    this.options.stage.setPointerCapture(event.pointerId)
    this.#dropWheel()
    this.#pointers.set(event.pointerId, this.#pointOf(event))
    if (this.#pointers.size === 1) {
      // What this finger does decides what the tap before it was.
      clearTimeout(this.#tap?.timer)
      // A tap that stops something is no more than that. The very end of a glide nobody sees.
      this.#caught =
        this.#scale.moving ||
        [this.#x, this.#y, this.#row, this.#pull].some(({ moving, speed }) => moving && Math.abs(speed) > SEEN)
      for (const track of this.#tracks) if (track !== this.#away) track.set(track.at)
      this.#begin("wait", event.timeStamp)
    } else if (this.#mode !== "turn" && this.#mode !== "pull") {
      this.#forgetTap()
      this.#row.spring(0, PACE.turn)
      this.#pull.spring(0, PACE.zoom)
      this.#begin("pinch", event.timeStamp)
    }
    this.#run()
  }

  /** From here on the fingers do this, from where they and the picture are now. */
  #begin(mode: Mode, time: number): void {
    this.#mode = mode
    const [one = { x: 0, y: 0 }, two = one] = this.#pointers.values()
    const reach = this.#reach()
    const { width, height } = this.#room
    const inside = { x: clamp(this.#x.at, -reach.x, reach.x), y: clamp(this.#y.at, -reach.y, reach.y) }
    const row = this.#row.at
    this.#from = {
      point: { x: (one.x + two.x) / 2, y: (one.y + two.y) / 2 },
      spread: Math.max(1, Math.hypot(one.x - two.x, one.y - two.y)),
      view:
        mode === "pinch"
          ? this.#view
          : {
              scale: this.#scale.at,
              x: inside.x + ungive(this.#x.at - inside.x, width),
              y: inside.y + ungive(this.#y.at - inside.y, height),
            },
      row: row === 0 || this.#beside(row < 0 ? 1 : -1) ? row : ungive(row, width),
      pull: this.#pull.at,
      time,
    }
    this.#meter.reset()
    this.#meter.add(this.#from.point, time)
  }

  readonly #onMove = (event: PointerEvent): void => {
    if (!this.#pointers.has(event.pointerId)) return
    // A menu took what would have said that the button was let go.
    if (event.pointerType === "mouse" && event.buttons === 0) return this.#onUp(event, false)
    this.#pointers.set(event.pointerId, this.#pointOf(event))
    const [one = { x: 0, y: 0 }, two = one] = this.#pointers.values()
    if (this.#mode === "pinch") {
      const middle = { x: (one.x + two.x) / 2, y: (one.y + two.y) / 2 }
      const by = Math.hypot(one.x - two.x, one.y - two.y) / this.#from.spread
      const most = this.#scales?.most ?? 1
      const scale = giveScale(ungiveScale(this.#from.view.scale, most) * by, most)
      this.#show(scaledAt(this.#from.view, this.#from.point, middle, scale))
      return this.#run()
    }
    const { point } = this.#from
    const by = { x: one.x - point.x, y: one.y - point.y }
    if (this.#mode === "wait") {
      const slop = event.pointerType === "mouse" ? SLOP.mouse : SLOP.touch
      if (Math.hypot(by.x, by.y) < slop) return
      this.#forgetTap()
      this.#begin(this.#dragOf(by), event.timeStamp)
      return
    }
    this.#meter.add(one, event.timeStamp)
    if (this.#mode === "pull") this.#pull.set(this.#from.pull + by.y)
    else if (this.#mode === "turn") this.#moveRow(this.#from.row + by.x)
    else if (this.#mode === "move") this.#moveView(by)
    else return
    this.#run()
  }

  #dragOf(by: Point): Mode {
    const sideways = Math.abs(by.x) > Math.abs(by.y)
    if (this.#scale.at > 1.01) {
      if (this.#isRead && !sideways) {
        // From inside it is read to its end. From there on it is pulled off the stage.
        const end = this.#reach().y
        if (this.#pull.at !== 0 || (by.y > 0 ? this.#y.at >= end - 1 : this.#y.at <= 1 - end)) return "pull"
      }
      // As in iOS: from inside the picture a drag ends at its edge, from the edge it goes on to the next one.
      const reach = this.#reach().x
      this.#turns = sideways && (by.x < 0 ? this.#x.at <= 1 - reach : this.#x.at >= reach - 1)
      if (!this.#turns) this.#row.spring(0, PACE.turn)
      return "move"
    }
    // One that is caught on its way goes on that way.
    if (this.#pull.at !== 0) return "pull"
    return sideways || Math.abs(this.#row.at) > SLOP.touch ? "turn" : "pull"
  }

  #moveRow(to: number): void {
    this.#row.set(to === 0 || this.#beside(to < 0 ? 1 : -1) ? to : give(to, this.#room.width))
  }

  #moveView(by: Point): void {
    const { view, row } = this.#from
    const reach = this.#reach()
    const moved = (to: number, end: number, room: number) => {
      const inside = clamp(to, -end, end)
      // Where all of it is in sight there is nowhere to go.
      return end === 0 ? 0 : inside + give(to - inside, room)
    }
    this.#y.set(moved(view.y + by.y, reach.y, this.#room.height))
    if (!this.#turns) return this.#x.set(moved(view.x + by.x, reach.x, this.#room.width))
    const to = view.x + row + by.x
    const inside = clamp(to, -reach.x, reach.x)
    this.#x.set(inside)
    this.#moveRow(to - inside)
  }

  #onUp(event: PointerEvent, lifted: boolean): void {
    const point = this.#pointers.get(event.pointerId)
    if (!point) return
    const mode = this.#mode
    const middle = this.#from.point
    this.#pointers.delete(event.pointerId)
    if (mode === "pinch") {
      const most = this.#scales?.most ?? 1
      const scale = this.#scale.at
      if (this.#pointers.size > 0 && scale > 1.01 && scale <= most) {
        // The finger that is left moves the picture on.
        this.#turns = false
        this.#begin("move", event.timeStamp)
      } else {
        this.#go(this.#restOf(this.#view, middle))
        this.#mode = this.#pointers.size > 0 ? "rest" : "none"
      }
      return
    }
    // The finger that is left goes on from here.
    if (this.#pointers.size > 0)
      return mode === "turn" || mode === "pull" ? this.#begin(mode, event.timeStamp) : undefined
    this.#mode = "none"
    const speed = lifted ? this.#meter.at(event.timeStamp) : { x: 0, y: 0 }
    if (mode === "wait") {
      const tapped = lifted && !this.#caught && event.timeStamp - this.#from.time < TAP_MS
      this.#settle({ x: 0, y: 0 })
      if (tapped) this.#onTap(point, event.pointerType === "mouse")
      else this.#forgetTap()
    } else if (mode === "pull" && this.#leavesWith(speed.y) && lifted) {
      this.#pull.speed = speed.y
      this.#close()
    } else if (mode !== "rest") this.#settle(speed)
  }

  #leavesWith(speed: number): boolean {
    // Who reads to the end flicks on there without a thought: only how far it is pulled counts.
    return leaves(this.#pull.at, this.#isRead ? 0 : speed, this.#room.height)
  }

  /** What the fingers let go of comes to rest: this picture, or the one beside it. */
  #settle(speed: Point): void {
    const step = turnOf(this.#row.at, speed.x, this.#room.width)
    if (step !== 0 && this.#beside(step)) return this.turn(step, "slide", speed.x)
    const reach = this.#reach()
    const turning = this.#row.at !== 0
    this.#row.spring(0, PACE.turn, turning ? speed.x : 0)
    this.#pull.spring(0, PACE.zoom, this.#pull.at === 0 ? 0 : speed.y)
    const { scale } = this.#restOf(this.#view, { x: 0, y: 0 })
    if (scale !== this.#scale.at) this.#go(this.#restOf(this.#view, { x: 0, y: 0 }))
    else {
      this.#x.fling(turning || reach.x === 0 ? 0 : speed.x, -reach.x, reach.x)
      this.#y.fling(reach.y === 0 ? 0 : speed.y, -reach.y, reach.y)
    }
    this.#run()
  }

  #onTap(point: Point, mouse: boolean): void {
    const first = this.#tap?.point
    this.#forgetTap()
    if (first && Math.hypot(point.x - first.x, point.y - first.y) < DOUBLE_PX) return this.zoom(point)
    if (mouse) {
      if (!this.#isOn(point)) return this.#close()
    } else if (!this.#isCloser) {
      const side = Math.min(SIDE_PX, this.#room.width / 8)
      const step = point.x < side - this.#room.width / 2 ? -1 : point.x > this.#room.width / 2 - side ? 1 : 0
      if (step !== 0 && this.#beside(step)) return this.turn(step, "at once")
    }
    const timer = setTimeout(() => {
      this.#tap = undefined
      if (!mouse) this.#close()
    }, DOUBLE_MS)
    this.#tap = { point, timer }
  }

  #forgetTap(): void {
    clearTimeout(this.#tap?.timer)
    this.#tap = undefined
  }

  #isOn({ x, y }: Point): boolean {
    const fit = this.#fitOf(this.#id)
    if (!fit) return false
    const { scale } = this.#view
    return Math.abs(x - this.#x.at) <= (fit.width * scale) / 2 && Math.abs(y - this.#y.at) <= (fit.height * scale) / 2
  }

  #close(): void {
    this.leave()
    this.options.onLeave()
  }

  // A mouse's wheel and a trackpad

  readonly #onWheel = (event: WheelEvent): void => {
    const { root, track } = this.options
    const isOut = this.#leaving || this.#away.at > 0.05 || root.dataset.marking !== undefined
    if (isOut || this.#pointers.size > 0) return event.preventDefault()
    // Browsers tell of two fingers that pinch as of a wheel with Ctrl.
    if (event.ctrlKey || event.metaKey) {
      event.preventDefault()
      const by = event.deltaY * (event.deltaMode === 1 ? 16 : 1)
      return this.#pinch(Math.exp(clamp(-by, -30, 30) * 0.01), this.#pointOf(event))
    }
    if (!track.contains(event.target as Node)) return this.#onButtons(event)
    // Among those of a trackpad one can look like a mouse's by chance.
    const notch = isNotch(event) && performance.now() - this.#wheeled > LIFTED_MS
    // A mouse reads to the top, and does not pull the picture off from there.
    if (notch && this.#isRead && event.deltaY < 0 && this.#y.at >= this.#reach().y - 1) return event.preventDefault()
    if (notch && !(this.#isRead && event.deltaX === 0)) {
      event.preventDefault()
      this.#onNotch(notchesOf(event), this.#pointOf(event))
      return this.#awaitWheelEnd()
    }
    // The two fingers of a pinch are not lifted at once, and what the last one does is no swipe.
    if (this.#wheel?.kind === "pinch" && !this.#holds) return event.preventDefault()
    if (this.#wheel) this.#endWheel()
    if (this.#leaving) return event.preventDefault()
    // The rest is the system's: how it goes along, glides, and stops at the next picture.
    this.#wheeled = performance.now()
    this.#finish()
  }

  /** Over a button, which is not in the track: a swipe turns once, until it has ended. */
  #onButtons(event: WheelEvent): void {
    event.preventDefault()
    const now = performance.now()
    if (now - this.#swipe.time > SCROLL_REST_MS) this.#swipe = { time: now, by: 0, turned: false }
    this.#swipe.time = now
    this.#swipe.by += Math.abs(event.deltaX) > Math.abs(event.deltaY) ? event.deltaX : 0
    if (this.#swipe.turned || Math.abs(this.#swipe.by) < SWIPE_PX) return
    this.#swipe.turned = true
    this.turn(this.#swipe.by > 0 ? 1 : -1)
  }

  /** A mouse's wheel brings a picture closer, and with Shift turns to the next. */
  #onNotch(by: Point, at: Point): void {
    const goesOn = this.#wheel !== undefined
    this.#wheel = { kind: "notch" }
    if (by.x !== 0) {
      const reach = this.#reach().x
      if (reach === 0) return goesOn ? undefined : this.turn(by.x > 0 ? 1 : -1)
      this.#x.spring(clamp(this.#x.goal - by.x * NOTCH.px, -reach, reach), PACE.zoom)
      return this.#run()
    }
    this.#scaleTo(this.#scale.goal * NOTCH.closer ** -by.y, at)
  }

  /** The track was scrolled: the pictures go where it is. */
  readonly #onScroll = ({ target }: Event): void => {
    const { track } = this.options
    const now = performance.now()
    const last = this.#scrolled
    const rests = now - this.#wheeled > LIFTED_MS
    const ms = Math.max(1, now - last.at)
    // What lay still for a while begins from there.
    const speed = ms > LIFTED_MS ? { row: 0, pull: 0 } : last.speed
    const left = track.scrollLeft
    const moved = left - last.left
    this.#scrolled = {
      ...last,
      left,
      at: now,
      goal: undefined,
      speed: { row: moved === 0 ? speed.row : -moved / ms, pull: speed.pull },
    }
    const isMarked = this.options.root.dataset.marking !== undefined
    const isOut =
      isMarked || this.#leaving || this.#away.at > 0.05 || this.#wheel !== undefined || this.#pointers.size > 0
    if (isOut || this.#tracks.some(({ moving }) => moving)) return
    const step = this.#room.width + GAP
    // It settles at the next page that way.
    const towards = moved > 0 ? Math.ceil((left - 1) / step) : Math.floor((left + 1) / step)
    // Safari goes on past the ends, and back.
    const page = clamp(towards, 0, this.#pictures.length - 1)
    const time = Number(document.timeline.currentTime ?? now)
    if (this.#places.at(-1)?.time === time) this.#places.pop()
    this.#places = [...this.#places.slice(-3), { left, pull: last.pull, time }]
    // After a flick the wheel goes on by itself for long.
    const glides = this.#glidesTo("left", page * step, last.goal === page * step)
    // A page in it tells of its own scroll as well: that says nothing about the track.
    const goal = moved === 0 ? last.goal : rests || glides ? page * step : undefined
    this.#scrolled.goal = goal
    const index = moved === 0 ? this.#index : clamp(Math.round((goal ?? left) / step), 0, this.#pictures.length - 1)
    const next = this.#pictures[index]
    if (!next) return
    if (next.id !== this.#id) {
      this.#before = { id: this.#id, view: this.#view }
      this.#id = next.id
      this.#compares = false
      this.#place()
      this.#layCell()
      this.#hide(next.id)
      this.options.onTurn(next.id)
    }
    // The browser rounds where it is.
    const row = index * step - (goal ?? left)
    if (moved !== 0) this.#row.set(Math.abs(row) < 1 ? 0 : row)
    const behind = (goal ?? last.left) - (last.goal ?? last.left)
    if (behind !== 0) this.#fallBehind(this.#lag.row, behind, speed.row, rests ? PACE.turn : PACE.flick)
    const cell = track.children[index]
    if (cell && target === cell) {
      const reach = this.#reach()
      const lead = leadOf(cell)
      const [x, y] = [reach.x - cell.scrollLeft, reach.y - Math.max(0, cell.scrollTop - lead)]
      if (Math.abs(x - this.#x.at) >= 1) this.#x.set(x)
      if (Math.abs(y - this.#y.at) >= 1) this.#y.set(y)
      const before = last.pull
      const pulled = Math.max(0, lead - cell.scrollTop)
      this.#places.at(-1)!.pull = pulled
      const settles = rests || this.#glidesTo("pull", pulled > before ? lead : 0, last.returns && pulled < before)
      // Let go far enough down, or flicked there.
      const closes = pulled > before && (rests ? pulled > lead * 0.4 : before > 0 && (settles || pulled > lead - 1))
      const returns = settles && (pulled < before || (pulled === before && last.returns))
      const pull = returns ? 0 : pulled
      this.#scrolled.pull = pulled
      this.#scrolled.returns = returns
      this.#scrolled.speed.pull = (pulled - before) / ms
      this.#pull.set(pull < 1 ? 0 : pull)
      const above = (last.returns ? 0 : before) - (returns ? 0 : before)
      if (above !== 0) this.#fallBehind(this.#lag.pull, above, speed.pull, rests ? PACE.turn : PACE.flick)
      if (closes) return this.#close()
    }
    clearTimeout(this.#scrolls)
    this.#scrolls = setTimeout(() => {
      this.#scrolls = undefined
    }, SCROLL_REST_MS)
    this.#run()
  }

  #glidesTo(way: "left" | "pull", goal: number, goesOn: boolean): boolean {
    const places = this.#places.map(({ time, [way]: at }) => ({ at, time }))
    return snapsTo(goal, places, goesOn)
  }

  /** The pictures stay where they are seen while the track goes on, and follow with the speed they had. */
  #fallBehind(lag: Track, by: number, speed: number, pace: number): void {
    const goes = lag.moving ? lag.speed : speed
    lag.at += by
    // Any faster and it would swing past.
    const most = pace * Math.abs(lag.at)
    lag.spring(0, pace, clamp(goes, -most, most))
  }

  /** Something else than the track moves the pictures now, from where they are seen. */
  #leaveTrack(): void {
    const { row, pull } = this.#lag
    if (!this.#scrolls && !row.moving && !pull.moving) return
    clearTimeout(this.#scrolls)
    this.#scrolls = undefined
    for (const [track, lag, pace] of [
      [this.#row, row, PACE.turn],
      [this.#pull, pull, PACE.zoom],
    ] as const) {
      const { at, speed } = lag
      lag.set(0)
      track.set(track.at + at)
      track.spring(0, pace, speed)
    }
  }

  /** What is on its way is there, and the track with it: the next scroll goes on from there. */
  #finish(): void {
    if (!this.#tracks.some(({ moving }) => moving)) return
    for (const track of this.#tracks) track.set(track.goal)
    this.#before = undefined
    this.#layTrack()
    this.#run()
  }

  /** Has the track where the picture is, with a page for each. */
  #layTrack(): void {
    const { track } = this.options
    while (track.children.length > this.#pictures.length) track.lastElementChild!.remove()
    while (track.children.length < this.#pictures.length) {
      const cell = document.createElement("div")
      // Browsers have Tab stop at what scrolls.
      cell.tabIndex = -1
      cell.append(document.createElement("div"), document.createElement("div"))
      track.append(cell)
    }
    this.#laid = { id: this.#id, index: this.#index }
    this.#places = []
    this.#layCell()
    scrollTo(track, this.#index * (this.#room.width + GAP) - this.#row.at, 0)
    this.#scrolled.left = track.scrollLeft
    this.#scrolled.goal = undefined
  }

  /**
   * The page of the picture that is shown can be scrolled as far as that goes. Of one on its way that is already so for
   * where it goes: a scroll that comes meanwhile would turn to the next. Over the top of one that is as at first is what
   * it is pulled down by.
   */
  #layCell(): void {
    const { track } = this.options
    const cell = track.children[this.#index]
    for (const other of track.children)
      if (other !== cell) for (const part of other.children) part.removeAttribute("style")
    if (!cell) return
    const reach = this.#reach(this.#scale.goal)
    const isAtTop = this.#scale.goal <= (this.#scales?.home ?? 1) * 1.01 && this.#y.goal >= reach.y - 1
    const lead = isAtTop ? Math.round(this.#room.height * PULLS) : 0
    ;(cell.firstElementChild as HTMLElement).style.height = `${lead}px`
    const { style } = cell.lastElementChild as HTMLElement
    style.width = reach.x > 0 ? `${this.#room.width + 2 * reach.x}px` : ""
    style.height = reach.y > 0 ? `${this.#room.height + 2 * reach.y}px` : ""
    const pull = Math.min(lead, Math.max(0, this.#pull.goal))
    scrollTo(cell, reach.x - this.#x.goal, lead + reach.y - this.#y.goal - pull)
    this.#scrolled.pull = pull
    this.#scrolled.returns = false
  }

  #pinch(factor: number, at: Point): void {
    const scales = this.#scales
    if (this.#leaving || this.#pointers.size > 0 || !scales) return
    if (this.#wheel?.kind !== "pinch") {
      this.#mode = "none"
      this.#leaveTrack()
      this.#row.spring(0, PACE.turn)
      this.#pull.spring(0, PACE.zoom)
      this.#wheel = { kind: "pinch", at, whole: this.#scale.at <= 1.01 }
    }
    this.#wheel.at = at
    const scale = giveScale(ungiveScale(this.#scale.at, scales.most) * factor, scales.most)
    this.#show(scaledAt(this.#view, at, at, scale))
    this.#awaitWheelEnd()
    this.#run()
  }

  #awaitWheelEnd(): void {
    clearTimeout(this.#wheelEnd)
    this.#holds = false
    this.#wheelEnd = setTimeout(() => {
      if (!this.#isHalfway) return this.#endWheel()
      this.#holds = true
      this.#wheelEnd = setTimeout(() => this.#endWheel(), HOLD_MS - WHEEL_REST_MS)
    }, WHEEL_REST_MS)
  }

  /** The picture is where it cannot stay once the fingers are gone. */
  get #isHalfway(): boolean {
    if (this.#wheel?.kind !== "pinch") return false
    const rest = this.#restOf(this.#view, this.#wheel.at)
    return rest.scale !== this.#scale.at || rest.x !== this.#x.at || rest.y !== this.#y.at
  }

  #endWheel(): void {
    const wheel = this.#wheel
    this.#dropWheel()
    if (wheel?.kind !== "pinch" || this.#leaving) return
    if (wheel.whole && this.#scale.at < PINCHED_AWAY) this.#close()
    else this.#go(this.#restOf(this.#view, wheel.at))
  }

  /** Something else moves the picture now. */
  #dropWheel(): void {
    clearTimeout(this.#wheelEnd)
    this.#holds = false
    this.#wheel = undefined
    this.#leaveTrack()
  }

  // Frames

  readonly #wake = (): void => {
    const { root } = this.options
    delete root.dataset.idle
    clearTimeout(this.#idle)
    this.#idle = setTimeout(() => {
      if (root.querySelector("button:is(:hover, :focus-visible)")) this.#wake()
      else root.dataset.idle = ""
    }, IDLE_MS)
  }

  #tellScale(): void {
    const { scale: label } = this.options
    const scale = this.#scale.at
    const before = this.#told
    this.#told = scale
    const size = this.#sizeOf(this.#id)
    const fit = this.#fitOf(this.#id)
    if (before === undefined || before === scale || this.#leaving || !size || !fit) return
    label.textContent = `${Math.round(((fit.width * scale) / size.width) * 100)}%`
    label.dataset.shown = ""
    clearTimeout(this.#telling)
    this.#telling = setTimeout(() => delete label.dataset.shown, TELL_MS)
  }

  #show({ scale, x, y }: View): void {
    this.#scale.set(scale)
    this.#x.set(x)
    this.#y.set(y)
  }

  /** All three at one pace and from standing still, so that what is under the finger stays there. */
  #go({ scale, x, y }: View): void {
    this.#scale.spring(scale, PACE.zoom, 0)
    this.#x.spring(x, PACE.zoom, 0)
    this.#y.spring(y, PACE.zoom, 0)
    this.#layCell()
    this.#run()
  }

  #run(): void {
    if (this.#frame !== 0) return
    this.#drawn = performance.now()
    this.options.root.dataset.moving = ""
    this.#frame = requestAnimationFrame(this.#tick)
  }

  readonly #tick = (now: number): void => {
    // After a while in the background it goes on, and does not jump.
    const ms = clamp(now - this.#drawn, 0, 64)
    this.#drawn = Math.max(now, this.#drawn)
    const lags = [this.#lag.row, this.#lag.pull]
    for (const track of [...this.#tracks, ...lags]) track.step(ms)
    if (this.#row.at + this.#lag.row.at === 0) this.#before = undefined
    this.#paint()
    const moves = [...this.#tracks, ...lags].some(({ moving }) => moving)
    if (moves || this.#pointers.size > 0 || this.#scrolls) {
      this.#frame = requestAnimationFrame(this.#tick)
      return
    }
    this.#frame = 0
    // Only now is a picture that is closer drawn as sharp as it is.
    delete this.options.root.dataset.moving
    if (!this.#leaving) {
      this.#sharpen(this.#id, this.#scale.at)
      this.#paint()
      this.#layTrack()
      return this.options.onRest?.()
    }
    this.#hide(undefined)
    this.options.onGone()
  }

  #paint(): void {
    const { root } = this.options
    const away = this.#away.at
    const pull = this.#pull.at + this.#lag.pull.at
    const pulled = Math.abs(pull)
    root.style.setProperty("--picture-ground", String((1 - Math.min(1, pulled / GROUND_PX)) * (1 - away)))
    root.style.setProperty("--picture-bars", String((1 - Math.min(1, pulled / BARS_PX)) * (1 - away)))
    const index = this.#index
    const width = this.#room.width + GAP
    this.#pictures.forEach(({ id }, i) => {
      const img = this.#images.get(id)
      if (!img) return
      const own = this.#compares && i === index - 1 ? this.#fitOf(this.#id) : undefined
      img.style.zIndex = own ? "1" : ""
      const fit = own ?? this.#fitOf(id)
      img.style.visibility = fit ? "visible" : "hidden"
      if (!fit) return
      const isShown = id === this.#id || own !== undefined
      const view = id === this.#before?.id ? this.#before.view : this.#homeOf(id)
      if (!isShown && id !== this.#before?.id) this.#sharpen(id, view.scale)
      const sharp = this.#sharp.get(own ? this.#id : id) ?? 1
      const [w, h] = [fit.width * sharp, fit.height * sharp]
      img.style.width = `${w}px`
      img.style.height = `${h}px`
      img.style.margin = `${-h / 2}px 0 0 ${-w / 2}px`
      if (isShown) return this.#paintShown(img, fit, sharp)
      const x = (i - index) * width + this.#row.at + this.#lag.row.at + view.x
      img.style.transform = `translate3d(${x}px, ${view.y}px, 0) scale(${view.scale / sharp})`
      img.style.clipPath = ""
      img.style.opacity = ""
    })
    this.#tellScale()
    const closer = this.#isCloser
    if (closer === this.#closer) return
    this.#closer = closer
    this.options.onCloser(closer)
  }

  /** The one that is shown, between the stage and its place on the page, which may show only a part of it. */
  #paintShown(img: HTMLElement, fit: Size, sharp: number): void {
    const away = this.#away.at
    const spot = this.#spot
    let { scale, x, y } = this.#view
    x += this.#row.at + this.#lag.row.at
    y += this.#pull.at + this.#lag.pull.at
    img.style.clipPath = ""
    img.style.opacity = ""
    if (this.#carried) {
      // The copy lies over it at first, and may take a frame or two to be there.
      img.style.opacity = String(Math.max(0, 1 - away * 3))
    } else if (away > 0 && spot) {
      const there = Math.max(spot.width / fit.width, spot.height / fit.height)
      const cut = { x: fit.width - spot.width / there, y: fit.height - spot.height / there }
      const [left, top] = [cut.x * spot.part.x, cut.y * spot.part.y]
      const sides = [top, cut.x - left, cut.y - top, left].map((side) => `${side * away * sharp}px`)
      img.style.clipPath = `inset(${sides.join(" ")} round ${(spot.radius / there) * away * sharp}px)`
      scale = mix(scale, there, away)
      x = mix(x, spot.x - (left - cut.x / 2) * there, away)
      y = mix(y, spot.y - (top - cut.y / 2) * there, away)
    } else if (away > 0 && this.#pull.at === 0) {
      scale *= 1 - away * 0.1
      img.style.opacity = String(1 - away)
    }
    img.style.transform = `translate3d(${x}px, ${y}px, 0) scale(${scale / sharp})`
  }
}

/** What is over the picture in its page of the track. */
const leadOf = (cell: Element) => (cell.firstElementChild as HTMLElement).offsetHeight

/** Only where it is not there yet: a scroll that goes on is not to be disturbed. */
function scrollTo(element: Element, left: number, top: number): void {
  if (Math.abs(element.scrollLeft - left) > 1) element.scrollLeft = left
  if (Math.abs(element.scrollTop - top) > 1) element.scrollTop = top
}

/** The corners a picture has on the page: its own, or those of what is just as large around it and cuts it. */
function cornerOf(thumb: Element, { width, height }: Size): number {
  let radius = 0
  for (let around: Element | null = thumb; around; around = around.parentElement) {
    const box = around.getBoundingClientRect()
    if (box.width > width + BORDERS || box.height > height + BORDERS) break
    radius = Math.max(radius, Number.parseFloat(getComputedStyle(around).borderTopLeftRadius) || 0)
  }
  return radius
}

/** Safari's own. */
type GestureEvent = UIEvent & { scale: number; clientX: number; clientY: number }
