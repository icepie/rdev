import { Undo2Icon } from "lucide-react"
import { type PointerEvent, useState } from "react"

import { Button } from "./button"
import { MARK, type Marks } from "./picture-file"
import type { Point, Size } from "./picture-math"

/** A line shorter than this was a slip, in px. */
const LEAST_PX = 6

/** Over a picture that lies still: a finger or a mouse draws on it. `place`: that of the picture in here. */
export function PictureMarks({
  place,
  word,
  onCancel,
  onDone,
}: {
  place: Point & Size
  /** On the button that ends it. */
  word: string
  onCancel: () => void
  /** `shown`: how wide the picture was then, in px. */
  onDone: (marks: Marks, shown: number) => Promise<void>
}) {
  const [marks, setMarks] = useState<Marks>([])
  const [line, setLine] = useState<{ pointer: number; points: Point[] }>()
  const [busy, setBusy] = useState(false)

  const pointOf = ({ clientX, clientY, currentTarget }: PointerEvent<Element>): Point => {
    const box = currentTarget.getBoundingClientRect()
    return { x: (clientX - box.left - place.x) / place.width, y: (clientY - box.top - place.y) / place.height }
  }
  const lengthOf = (points: readonly Point[]) =>
    Math.max(
      ...points.map(({ x, y }) => Math.hypot((x - points[0]!.x) * place.width, (y - points[0]!.y) * place.height)),
    )
  const end = () => {
    if (line && lengthOf(line.points) >= LEAST_PX) setMarks([...marks, line.points])
    setLine(undefined)
  }
  const all = line ? [...marks, line.points] : marks
  return (
    <>
      <svg
        data-slot="picture-marks"
        aria-label="Draw on the picture"
        onPointerDown={(event) => {
          if (event.button !== 0 || line || busy) return
          event.currentTarget.setPointerCapture(event.pointerId)
          setLine({ pointer: event.pointerId, points: [pointOf(event)] })
        }}
        onPointerMove={(event) => {
          if (event.pointerId !== line?.pointer) return
          const point = pointOf(event)
          setLine((now) => now && { ...now, points: [...now.points, point] })
        }}
        onPointerUp={(event) => event.pointerId === line?.pointer && end()}
        onPointerCancel={(event) => event.pointerId === line?.pointer && setLine(undefined)}
      >
        {all.map((points, i) => {
          const path = points.map(({ x, y }) => `${place.x + x * place.width},${place.y + y * place.height}`).join(" ")
          return (
            <g key={i} fill="none" strokeLinecap="round" strokeLinejoin="round">
              <polyline points={path} stroke={MARK.around} strokeWidth={MARK.width + 2 * MARK.border} />
              <polyline points={path} stroke={MARK.color} strokeWidth={MARK.width} />
            </g>
          )
        })}
      </svg>
      <div data-slot="picture-tools">
        <Button variant="ghost" onClick={onCancel}>
          Cancel
        </Button>
        <Button
          variant="ghost"
          size="icon-lg"
          aria-label="Undo"
          title="Undo"
          disabled={marks.length === 0 || busy}
          onClick={() => setMarks(marks.slice(0, -1))}
        >
          <Undo2Icon />
        </Button>
        <Button
          variant="ghost"
          busy={busy}
          disabled={marks.length === 0 || busy}
          onClick={() => {
            setBusy(true)
            void onDone(marks, place.width).finally(() => setBusy(false))
          }}
        >
          {word}
        </Button>
      </div>
    </>
  )
}
