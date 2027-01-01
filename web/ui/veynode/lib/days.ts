/** A day as "2026-12-25". It is in no time zone, so each is 24 hours long, also where the clocks change. */
export type Day = string

const DAY = 24 * 60 * 60_000

const dayAt = (utc: number): Day => new Date(utc).toISOString().slice(0, 10)

/** Which day it is then on this device. */
export function dayOf(at: number): Day {
  const date = new Date(at)
  return dayAt(Date.UTC(date.getFullYear(), date.getMonth(), date.getDate()))
}

/** The same time of the clock on another day. */
export function onDay(at: number, day: Day): number {
  const [date, to] = [new Date(at), new Date(day)]
  return date.setFullYear(to.getUTCFullYear(), to.getUTCMonth(), to.getUTCDate())
}

export const addDays = (day: Day, days: number): Day => dayAt(Date.parse(day) + days * DAY)

/** The same day of another month, or its last one if it is shorter. */
export function addMonths(day: Day, months: number): Day {
  const date = new Date(day)
  const [year, month] = [date.getUTCFullYear(), date.getUTCMonth() + months]
  const last = new Date(Date.UTC(year, month + 1, 0)).getUTCDate()
  return dayAt(Date.UTC(year, month, Math.min(date.getUTCDate(), last)))
}

/** How far a day is into its week. `first`: the day a week begins with, 0 for Sunday. */
const intoWeek = (day: Day, first: number) => (new Date(day).getUTCDay() - first + 7) % 7

/** The weeks that show the month of a day. Always six, so that every month is equally tall. */
export function weeksOf(day: Day, first: number): Day[][] {
  const start = `${day.slice(0, 7)}-01`
  const from = addDays(start, -intoWeek(start, first))
  return Array.from({ length: 6 }, (_, week) => Array.from({ length: 7 }, (_, at) => addDays(from, week * 7 + at)))
}

/** Where a key leads to in a calendar, if it does. */
export function dayByKey(day: Day, { key, shiftKey }: { key: string; shiftKey: boolean }, first: number) {
  switch (key) {
    case "ArrowLeft":
      return addDays(day, -1)
    case "ArrowRight":
      return addDays(day, 1)
    case "ArrowUp":
      return addDays(day, -7)
    case "ArrowDown":
      return addDays(day, 7)
    case "Home":
      return addDays(day, -intoWeek(day, first))
    case "End":
      return addDays(day, 6 - intoWeek(day, first))
    case "PageUp":
      return addMonths(day, shiftKey ? -12 : -1)
    case "PageDown":
      return addMonths(day, shiftKey ? 12 : 1)
    default:
      return undefined
  }
}

type WeekInfo = { firstDay: number }

/** The day a week begins with where this device is from, 0 for Sunday. Monday where the browser does not know. */
export function firstOfWeek(): number {
  // Browsers have the one or the other, and the types have neither.
  const locale = new Intl.Locale(navigator.language) as { getWeekInfo?: () => WeekInfo; weekInfo?: WeekInfo }
  return ((locale.getWeekInfo?.() ?? locale.weekInfo)?.firstDay ?? 1) % 7
}
