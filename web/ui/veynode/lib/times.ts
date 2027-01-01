/*
 * Times and days, written the same everywhere: English words, on the clock of this device. A page that is rendered
 * ahead has no device, so it must not show any: they all come from what a node said.
 */

const MINUTE = 60_000
const HOUR = 60 * MINUTE
const DAY = 24 * HOUR
const WEEK = 7 * DAY
const YEAR = 365 * DAY
const DATE = { month: "short", day: "numeric" } as const

const looks = {
  clock: { hour: "numeric", minute: "2-digit" },
  date: DATE,
  dateOfYear: { ...DATE, year: "numeric" },
  weekday: { weekday: "short" },
  month: { month: "short", year: "numeric" },
} as const satisfies Record<string, Intl.DateTimeFormatOptions>

type Look = keyof typeof looks

/** Whether this device counts its hours to 12. A browser says what goes with its language, not what the system is set to. */
const countsToTwelve = () => new Intl.DateTimeFormat(undefined, { hour: "numeric" }).resolvedOptions().hour12 === true

/** The formats as they are at a moment. Each is made once: that is slow, and lists have hundreds of rows. */
export function timesAt(now: number, toTwelve: boolean) {
  const [today, year] = [new Date(now).setHours(0, 0, 0, 0), new Date(now).getFullYear()]
  const tomorrow = new Date(today).setDate(new Date(today).getDate() + 1)
  const hours = toTwelve ? ({ hourCycle: "h12" } as const) : ({ hourCycle: "h23", hour: "2-digit" } as const)
  const made: { [look in Look]?: Intl.DateTimeFormat } = {}
  const write = (look: Look, at: number) => {
    const options: Intl.DateTimeFormatOptions = looks[look]
    made[look] ??= new Intl.DateTimeFormat("en-US", options.hour ? { ...options, ...hours } : options)
    return made[look].format(at)
  }
  const isToday = (at: number) => at >= today && at < tomorrow
  const clock = (at: number) => write("clock", at)
  const date = (at: number) => write(new Date(at).getFullYear() === year ? "date" : "dateOfYear", at)
  const yesterday = new Date(today).setDate(new Date(today).getDate() - 1)
  const whole = (at: number) => `${date(at)}, ${clock(at)}`
  return {
    isToday,
    clock,
    date,
    whole,
    time: (at: number) => (isToday(at) ? clock(at) : whole(at)),
    when: (at: number) => (isToday(at) ? clock(at) : date(at)),
    dayAndTime: (at: number) =>
      isToday(at) ? `Today at ${clock(at)}` : at >= yesterday && at < today ? `Yesterday at ${clock(at)}` : whole(at),
    weekday: (at: number) => write("weekday", at),
    month: (at: number) => (new Date(at).getFullYear() === year ? undefined : write("month", at)),
    toTwelve,
  }
}

let made: { at: number; times: ReturnType<typeof timesAt> } | undefined

/** Not for good: the day ends, and people travel. */
function times() {
  const now = Date.now()
  const since = now - (made?.at ?? 0)
  if (!made || since < 0 || since > MINUTE || !made.times.isToday(now))
    made = { at: now, times: timesAt(now, countsToTwelve()) }
  return made.times
}

/** The time alone: "15:40" or "3:40 PM", as this device has it. */
export const clockOf = (at: number): string => times().clock(at)

/** Whether it is written as "3:40 PM". */
export const hasHalves = (): boolean => times().toTwelve

/** "Dec 24", with its year only when that is another one. */
export const dateOf = (at: number): string => times().date(at)

/** "Thu". */
export const weekdayOf = (at: number): string => times().weekday(at)

/** "Dec 24, 09:00". */
export const dateAndTimeOf = (at: number): string => times().whole(at)

/** "15:40", or "Dec 24, 09:00" on another day. */
export const timeOf = (at: number): string => times().time(at)

/** For a table: "Today at 15:40", "Yesterday at 15:40", or "Dec 24, 09:00". */
export const dayAndTimeOf = (at: number): string => times().dayAndTime(at)

/** The same in a sentence: "at 15:40", or "on Dec 24, 09:00". */
export const atTimeOf = (at: number): string => `${times().isToday(at) ? "at" : "on"} ${timeOf(at)}`

/** For a list: "15:40", or "Dec 24" on another day. */
export const whenOf = (at: number): string => times().when(at)

/** The same in eight letters at most: of another year only the month, "Dec 2025". */
export const shortWhenOf = (at: number): string => times().month(at) ?? whenOf(at)

/** How long ago a moment was, in words: "just now", "20 min ago", "2 h ago", "3 d ago". */
export function agoOf(at: number, now = Date.now()): string {
  const age = ageOf(at, now)
  return age === "now" ? "just now" : `${age.slice(0, -1)} ${age.endsWith("m") ? "min" : age.slice(-1)} ago`
}

/** How long ago a moment was, in a compact form for narrow rows: "now", "45m", "2h", "3d", "4w", "1y". */
export function ageOf(at: number, now = Date.now()): string {
  const elapsed = Math.max(0, now - at)
  if (elapsed < MINUTE) return "now"
  if (elapsed < HOUR) return `${Math.floor(elapsed / MINUTE)}m`
  if (elapsed < DAY) return `${Math.floor(elapsed / HOUR)}h`
  if (elapsed < WEEK) return `${Math.floor(elapsed / DAY)}d`
  if (elapsed < YEAR) return `${Math.floor(elapsed / WEEK)}w`
  return `${Math.floor(elapsed / YEAR)}y`
}
