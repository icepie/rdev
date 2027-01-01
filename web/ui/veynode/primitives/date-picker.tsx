import { ChevronDownIcon } from "lucide-react"
import { useRef, useState } from "react"

import { useIsMobile } from "../hooks/use-mobile"
import { dayOf, onDay } from "../lib/days"
import { dateOf, hasHalves, weekdayOf } from "../lib/times"
import { Calendar } from "./calendar"
import { Dialog, DialogContent, DialogHeader, DialogTitle, DialogTrigger } from "./dialog"
import { Popover, PopoverContent, PopoverTrigger } from "./popover"
import { Select, SelectContent, SelectItem, SelectTrigger, SelectValue, selectTriggerLook } from "./select"

type MomentProps = {
  /** What it is the day or the time of, for those who do not see the row it is in. */
  label: string
  /** A moment, in ms. Each of the two changes its part of it, by the clock of this device. */
  value: number
  /** Nothing before this moment can be chosen. */
  min?: number
  onChange: (at: number) => void
}

/** The day of a moment, chosen in a calendar: at its button, on a phone in a dialog. It looks like a select. */
export function DatePicker({ label, value, min, onChange }: MomentProps) {
  const phone = useIsMobile()
  const [open, setOpen] = useState(false)
  const day = useRef<HTMLButtonElement>(null)
  const button = (
    <button type="button" data-slot="select-trigger" data-size="default" className={selectTriggerLook}>
      <span className="sr-only">{label}: </span>
      {weekdayOf(value)}, {dateOf(value)}
      <ChevronDownIcon className="text-muted-foreground" />
    </button>
  )
  const calendar = (
    <Calendar
      dayRef={day}
      value={dayOf(value)}
      min={min === undefined ? undefined : dayOf(min)}
      onChoose={(to) => {
        setOpen(false)
        onChange(notBefore(min, onDay(value, to)))
      }}
    />
  )
  if (phone)
    return (
      <Dialog open={open} onOpenChange={(to) => setOpen(to)}>
        <DialogTrigger render={button} />
        <DialogContent initialFocus={day}>
          <DialogHeader>
            <DialogTitle>{label}</DialogTitle>
          </DialogHeader>
          {calendar}
        </DialogContent>
      </Dialog>
    )
  return (
    <Popover open={open} onOpenChange={(to) => setOpen(to)}>
      <PopoverTrigger render={button} />
      <PopoverContent align="end" className="w-auto p-3" aria-label={label} initialFocus={day}>
        {calendar}
      </PopoverContent>
    </Popover>
  )
}

/** The time of a moment: its hour, and its minute in steps of five; then AM or PM. What is over is not among them. */
export function TimePicker({ label, value, min, onChange }: MomentProps) {
  const date = new Date(value)
  const [hour, minute] = [date.getHours(), date.getMinutes()]
  const at = (hour: number, minute: number) => new Date(value).setHours(hour, minute, 0, 0)
  const halves = hasHalves()
  const half = hour < 12 ? 0 : 12
  const isOver = (at: number) => min !== undefined && at < min
  return (
    <div role="group" aria-label={label} className="flex items-center">
      <Part
        label="Hour"
        value={hour}
        among={HOURS.filter((hour) => !isOver(at(hour, 55)) && (!halves || hour < 12 === half < 12))}
        write={(hour) => (halves ? String(hour % 12 || 12) : twoDigits(hour))}
        onChoose={(hour) => onChange(notBefore(min, at(hour, minute)))}
      />
      <span aria-hidden="true" className="text-muted-foreground">
        :
      </span>
      <Part
        label="Minute"
        value={minute}
        among={MINUTES.filter((minute) => !isOver(at(hour, minute)))}
        write={twoDigits}
        onChoose={(minute) => onChange(at(hour, minute))}
      />
      {halves && (
        <Part
          label="AM or PM"
          value={half}
          among={[0, 12].filter((half) => !isOver(at(half + 11, 55)))}
          write={(half) => (half === 0 ? "AM" : "PM")}
          onChoose={(half) => onChange(notBefore(min, at((hour % 12) + half, minute)))}
        />
      )}
    </div>
  )
}

const HOURS = Array.from({ length: 24 }, (_, hour) => hour)
const MINUTES = Array.from({ length: 12 }, (_, step) => step * 5)

type PartProps = {
  label: string
  value: number
  among: number[]
  write: (value: number) => string
  onChoose: (value: number) => void
}

function Part({ label, value, among, write, onChoose }: PartProps) {
  const choices = among.includes(value) ? among : [...among, value].toSorted((a, b) => a - b)
  return (
    <Select value={value} onValueChange={(to) => to !== null && onChoose(to)}>
      <SelectTrigger aria-label={label}>
        <SelectValue>{write}</SelectValue>
      </SelectTrigger>
      <SelectContent
        align="end"
        alignItemWithTrigger={false}
        className="max-h-[min(var(--available-height),18rem)] w-auto min-w-20"
      >
        {choices.map((choice) => (
          <SelectItem key={choice} value={choice}>
            {write(choice)}
          </SelectItem>
        ))}
      </SelectContent>
    </Select>
  )
}

const twoDigits = (part: number) => String(part).padStart(2, "0")

const notBefore = (min = Number.NEGATIVE_INFINITY, at: number) => Math.max(min, at)
