import type { Point } from "./picture-math"

/** Kinds that everybody takes. Any other, such as an SVG, is drawn. */
const TAKEN = /^image\/(png|jpeg|gif|webp)$/
/** More than this no iPhone draws in one. */
const MOST_PX = 16_000_000

/** Lines that somebody drew on a picture, each point from 0 to 1 of its width and height. */
export type Marks = readonly (readonly Point[])[]
/** How a line is drawn: its color and the one around it, with which it shows on any picture. */
export const MARK = { color: "#ff3b30", around: "#fff", width: 4, border: 1.5 }

/** A picture of the page as a file. `marks`: drawn on it, for a picture that is `shown` so many px wide. */
export async function fileOfPicture(
  img: HTMLImageElement,
  name: string,
  { marks = [], shown = 0 }: { marks?: Marks; shown?: number } = {},
): Promise<File> {
  const own = await (await fetch(img.src)).blob()
  if (marks.length === 0 && TAKEN.test(own.type)) return new File([own], name, { type: own.type })
  // A photo is many times larger as a PNG.
  const type = own.type === "image/jpeg" ? own.type : "image/png"
  const blob = await drawn(img, type, marks, shown)
  const base = name.replace(/\.[a-z\d]+$/i, "")
  return new File([blob], `${base}${marks.length > 0 ? "-marked" : ""}.${type === "image/png" ? "png" : "jpg"}`, {
    type,
  })
}

/** The same for the clipboard, which takes only PNG. */
export const pngOfPicture = (img: HTMLImageElement): Promise<Blob> => drawn(img, "image/png")

async function drawn(img: HTMLImageElement, type: string, marks: Marks = [], shown = 0): Promise<Blob> {
  const [ownWidth, ownHeight] = [img.naturalWidth || 1, img.naturalHeight || 1]
  const by = Math.min(1, Math.sqrt(MOST_PX / (ownWidth * ownHeight)))
  const canvas = document.createElement("canvas")
  const width = (canvas.width = Math.max(1, Math.floor(ownWidth * by)))
  const height = (canvas.height = Math.max(1, Math.floor(ownHeight * by)))
  const context = canvas.getContext("2d")
  if (!context) throw new Error("This picture cannot be drawn")
  context.drawImage(img, 0, 0, width, height)
  context.lineCap = context.lineJoin = "round"
  // As thick as it was on the screen.
  const px = shown > 0 ? width / shown : 1
  for (const line of marks) {
    const path = new Path2D()
    for (const { x, y } of line) path.lineTo(x * width, y * height)
    for (const [color, thick] of [
      [MARK.around, MARK.width + 2 * MARK.border],
      [MARK.color, MARK.width],
    ] as const) {
      context.strokeStyle = color
      context.lineWidth = thick * px
      context.stroke(path)
    }
  }
  return new Promise((resolve, reject) =>
    canvas.toBlob((blob) => (blob ? resolve(blob) : reject(new Error("This picture cannot be drawn"))), type, 0.92),
  )
}
