import { ChevronLeftIcon, ChevronRightIcon } from "lucide-react"
import { type KeyboardEvent, type Ref, useEffect, useId, useRef, useState } from "react"

import { addMonths, type Day, dayByKey, dayOf, firstOfWeek, weeksOf } from "../lib/days"
import { Button } from "./button"

const look = (options: Intl.DateTimeFormatOptions) => {
  const format = new Intl.DateTimeFormat("en-US", { ...options, timeZone: "UTC" })
  return (day: Day) => format.format(new Date(day))
}
const monthOf = look({ month: "long", year: "numeric" })
const wholeOf = look({ dateStyle: "full" })
const weekdayOf = look({ weekday: "long" })

export type CalendarProps = {
  value: Day
  /** No day before this one can be chosen. */
  min?: Day | undefined
  onChoose: (day: Day) => void
  /** The day the keyboard is at, for what opens the calendar to give it the focus. */
  dayRef?: Ref<HTMLButtonElement>
}

/** A month, to choose a day in. Arrow keys go from day to day, Page Up and Down to other months, with Shift years. */
export function Calendar({ value, min = "", onChoose, dayRef }: CalendarProps) {
  const [today] = useState(() => dayOf(Date.now()))
  const [first] = useState(firstOfWeek)
  // Where the keyboard is. Its month is the one that is shown.
  const [at, setAt] = useState(value)
  const title = useId()
  const table = useRef<HTMLTableElement>(null)
  const byKey = useRef(false)
  useEffect(() => {
    if (byKey.current) table.current?.querySelector<HTMLElement>('[tabindex="0"]')?.focus()
    byKey.current = false
  }, [at])

  const go = (day: Day) => setAt(day < min ? min : day)
  const onKeyDown = (event: KeyboardEvent) => {
    if (event.altKey || event.ctrlKey || event.metaKey) return
    const to = dayByKey(at, event, first)
    if (to === undefined) return
    event.preventDefault()
    byKey.current = true
    go(to)
  }

  const month = at.slice(0, 7)
  const weeks = weeksOf(at, first)
  return (
    <div data-slot="calendar">
      <div className="flex items-center gap-1 pb-2">
        <div id={title} aria-live="polite" className="flex-1 pl-3 font-semibold">
          {monthOf(at)}
        </div>
        <Button
          variant="ghost"
          size="icon"
          aria-label="Previous month"
          disabled={month <= min.slice(0, 7)}
          onClick={() => go(addMonths(at, -1))}
        >
          <ChevronLeftIcon />
        </Button>
        <Button variant="ghost" size="icon" aria-label="Next month" onClick={() => go(addMonths(at, 1))}>
          <ChevronRightIcon />
        </Button>
      </div>
      <table ref={table} role="grid" aria-labelledby={title} onKeyDown={onKeyDown}>
        <thead>
          <tr>
            {weeks[0]?.map((day) => (
              <th key={day} scope="col" abbr={weekdayOf(day)}>
                {weekdayOf(day).slice(0, 2)}
              </th>
            ))}
          </tr>
        </thead>
        <tbody>
          {weeks.map((week) => (
            <tr key={week[0]}>
              {week.map((day) => (
                <td key={day} aria-selected={day === value}>
                  <button
                    ref={day === at ? dayRef : undefined}
                    type="button"
                    data-slot="calendar-day"
                    data-outside={day.startsWith(month) ? undefined : ""}
                    aria-label={wholeOf(day)}
                    aria-current={day === today ? "date" : undefined}
                    tabIndex={day === at ? 0 : -1}
                    disabled={day < min}
                    onClick={() => onChoose(day)}
                  >
                    {Number(day.slice(8))}
                  </button>
                </td>
              ))}
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  )
}
