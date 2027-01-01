import {
  CheckIcon,
  ChevronLeftIcon,
  ChevronRightIcon,
  CopyIcon,
  DownloadIcon,
  MessageSquarePlusIcon,
  PencilIcon,
  ShareIcon,
  SquareSplitHorizontalIcon,
  XIcon,
  ZoomInIcon,
  ZoomOutIcon,
} from "lucide-react"
import { type KeyboardEvent, type ReactNode, useEffect, useLayoutEffect, useRef, useState } from "react"

import { useCloseRequest } from "../hooks/use-close-request"
import { Button } from "./button"
import { IconSwap } from "./icon-swap"
import { fileOfPicture, pngOfPicture } from "./picture-file"
import { PictureMarks } from "./picture-marks"
import { PictureStage } from "./picture-stage"
import { Spinner } from "./spinner"
import { saveFile, sharesFile } from "./save-file"
import { toast } from "./toast"
import { useCopy } from "./use-copy"

export type ViewerPicture = {
  id: string
  /** Undefined while it is on its way, null when it does not come. */
  src?: string | null | undefined
  /** `src` is a smaller copy, shown until the picture itself is here. That one is saved. */
  isCopy?: boolean | undefined
  alt: string
  /** What the file is called when it is saved. */
  name: string
  /** Known before it is loaded, it comes from its place on the page at once. */
  width?: number | undefined
  height?: number | undefined
}

export type PictureViewerProps = {
  /** Those to turn to, in order. */
  pictures: readonly ViewerPicture[]
  /** The one it opens with. */
  first: string
  /** Another one is shown. */
  onTurn?: ((id: string) => void) | undefined
  /** The picture on the page: this one comes from there and goes back to it. */
  thumbOf: (id: string) => HTMLImageElement | null | undefined
  /**
   * Takes the picture as a file, to go with the next words. `from`: where it is on the screen. Then the viewer closes.
   * True: a copy flies from there, so the picture does not go back to its place as well.
   */
  onAdd?: ((file: File, from: DOMRect) => Promise<boolean | void>) | undefined
  /** Takes one that the person drew on. `word`: on the button for it. Then the viewer closes. */
  marked?: { word: string; take: (file: File, id: string, from: DOMRect) => Promise<boolean | void> } | undefined
  /** In place of a picture that is not there. */
  empty?: ReactNode
  /** The person closes it. It is already on its way then. */
  onClose: () => void
  /** Closed, and on its way off the screen. */
  closing: boolean
  onGone: () => void
}

/**
 * Pictures on the whole screen, moved as in Telegram: two fingers or a double tap bring one closer, a swipe turns to
 * the next, a tap or a pull up or down puts it back. A long one begins at its top, to be read. How it moves is in
 * picture-stage.ts.
 */
export function PictureViewer(props: PictureViewerProps) {
  const { pictures, first, empty, closing, onAdd, marked } = props
  const root = useRef<HTMLDivElement>(null)
  const area = useRef<HTMLDivElement>(null)
  const bar = useRef<HTMLDivElement>(null)
  const track = useRef<HTMLDivElement>(null)
  const scale = useRef<HTMLSpanElement>(null)
  const stage = useRef<PictureStage | null>(null)
  const now = useRef(props)
  // The first of the layout effects: the others find these.
  useLayoutEffect(() => {
    now.current = props
  })
  const [shown, setShown] = useState(first)
  const [closer, setCloser] = useState(false)
  const [left, setLeft] = useState(false)
  const [broken, setBroken] = useState<ReadonlySet<string>>(new Set())
  /** Of those that were loaded, how wide they are for their height. */
  const [shapes, setShapes] = useState<ReadonlyMap<string, number>>(new Map())
  const [comparing, setComparing] = useState(false)
  const [marking, setMarking] = useState(false)
  /** Where the picture lies that is drawn on. */
  const [place, setPlace] = useState<ReturnType<PictureStage["where"]>>()
  const [adding, setAdding] = useState(false)
  const [copied, copy] = useCopy("Could not copy the picture")
  const index = pictures.findIndex(({ id }) => id === shown)
  const picture = pictures[index]
  const near = picture ? pictures.slice(Math.max(0, index - 1), index + 2) : []

  useLayoutEffect(() => {
    if (!root.current || !area.current || !track.current || !scale.current) return
    const made = new PictureStage(first, {
      root: root.current,
      stage: area.current,
      track: track.current,
      scale: scale.current,
      bar: bar.current,
      onRest: () => setPlace((now) => now && made.where()),
      thumbOf: (id) => now.current.thumbOf(id),
      onTurn: (id) => {
        setShown(id)
        setComparing(false)
        now.current.onTurn?.(id)
      },
      onCloser: setCloser,
      onLeave: () => now.current.onClose(),
      onGone: () => setLeft(true),
    })
    stage.current = made
    return () => {
      made.dispose()
      stage.current = null
    }
    // It opens with the first one and turns by itself from then on.
    // oxlint-disable-next-line react/exhaustive-deps
  }, [])
  useLayoutEffect(() => stage.current?.update(pictures))
  useLayoutEffect(() => {
    setLeft(false)
    if (closing) stage.current?.leave()
    else stage.current?.open()
  }, [closing])
  // A finger may have put it back before the address says that it is closed.
  useEffect(() => {
    if (left && closing) now.current.onGone()
  }, [left, closing])

  // A button that is gone or disabled takes the keys with it.
  useEffect(() => {
    const { activeElement } = document
    const isLost = !activeElement || activeElement === document.body || activeElement.matches(":disabled")
    if (!closing && isLost) root.current?.focus({ preventScroll: true })
  })

  const close = (carried = false) => {
    stage.current?.leave(carried)
    now.current.onClose()
  }
  const shares = sharesFile()
  // The sheet of a phone has it.
  const copies = !shares && typeof navigator.clipboard?.write === "function"
  /** The picture itself is here, and not only a copy. */
  const isHere = !!picture?.src && !picture.isCopy && shapes.has(shown) && !broken.has(shown)
  const before = pictures[index - 1]
  // Only of the same shape are they two states of one thing.
  const compares = !!before && Math.abs((shapes.get(before.id) ?? 0) / (shapes.get(shown) ?? 1) - 1) < 0.02
  const compare = (on: boolean) => {
    if (on && !compares) return
    stage.current?.compare(on)
    setComparing(on)
  }
  const imgOf = () => area.current?.querySelector<HTMLImageElement>(`img[data-id="${CSS.escape(shown)}"]`)
  const copyPicture = () => {
    const img = imgOf()
    if (img && isHere) void copy(() => new ClipboardItem({ "image/png": pngOfPicture(img) }))
  }
  /** Hands it on and closes. What went wrong is said, and the picture stays. */
  const give = async (
    make: (img: HTMLImageElement) => Promise<File>,
    take: (file: File, from: DOMRect) => Promise<boolean | void>,
  ) => {
    const img = imgOf()
    if (!img) return
    try {
      close((await take(await make(img), img.getBoundingClientRect())) === true)
    } catch {
      toast.error("The picture could not be added", { sticker: "picture" })
    }
  }
  const beginMarking = () => {
    stage.current?.halt()
    setPlace(stage.current?.where())
    setMarking(true)
  }
  const endMarking = () => {
    setMarking(false)
    setPlace(undefined)
    stage.current?.halt()
    root.current?.focus({ preventScroll: true })
  }
  useCloseRequest(marking, endMarking)
  const onKeyDown = (event: KeyboardEvent) => {
    if (marking) {
      if (event.key !== "Escape") return
      event.preventDefault()
      return endMarking()
    }
    if ((event.metaKey || event.ctrlKey) && event.key === "c" && copies) {
      event.preventDefault()
      return copyPicture()
    }
    if (event.altKey || event.ctrlKey || event.metaKey) return
    if (event.key === "Escape") close()
    else if (event.key === "ArrowLeft") stage.current?.turn(-1)
    else if (event.key === "ArrowRight") stage.current?.turn(1)
    else if (event.key === "+" || event.key === "=") stage.current?.zoomBy(1.5)
    else if (event.key === "-") stage.current?.zoomBy(1 / 1.5)
    else if (event.key === "0") stage.current?.zoomBy(0)
    else if (event.key === "1") stage.current?.zoomToOwn()
    else if (event.key === "ArrowDown") stage.current?.read(80)
    else if (event.key === "ArrowUp") stage.current?.read(-80)
    else if (event.key === "PageDown") stage.current?.read("page")
    else if (event.key === "PageUp") stage.current?.read("page back")
    else if (event.key === "c") compare(true)
    else return
    event.preventDefault()
  }

  return (
    <div
      ref={root}
      role="dialog"
      aria-modal="true"
      aria-label="Picture"
      tabIndex={-1}
      data-slot="picture-viewer"
      data-closer={closer ? "" : undefined}
      data-marking={marking ? "" : undefined}
      // White on black in both themes.
      className="dark"
      onKeyDown={onKeyDown}
      onKeyUp={(event) => event.key === "c" && comparing && compare(false)}
    >
      <div ref={area} data-slot="picture-stage">
        {near.map(({ id, src, alt }) => (
          <img
            key={id}
            data-id={id}
            src={src ?? undefined}
            alt={alt}
            aria-hidden={id !== shown}
            draggable={false}
            // It takes the place of the one on the page in the same frame.
            decoding="sync"
            onLoad={({ currentTarget: { naturalWidth, naturalHeight } }) => {
              stage.current?.update(pictures)
              setShapes((all) => new Map(all).set(id, naturalWidth / Math.max(1, naturalHeight)))
            }}
            onError={() => setBroken((ids) => new Set(ids).add(id))}
          />
        ))}
        <div ref={track} data-slot="picture-track" aria-hidden tabIndex={-1} />
        {(!picture?.src || broken.has(shown)) && (
          <div data-slot="picture-empty">
            {!picture ? empty : picture.src === undefined ? <Spinner /> : "This picture cannot be shown"}
          </div>
        )}
      </div>
      <div ref={bar} data-slot="picture-bar">
        <Button variant="ghost" size="icon-lg" aria-label="Close" onClick={() => close()}>
          <XIcon />
        </Button>
        <span aria-live="polite" className="text-sm font-medium tabular-nums">
          {picture && pictures.length > 1 && `${comparing ? index : index + 1} of ${pictures.length}`}
        </span>
        {picture && (
          <div className="flex gap-1">
            <Button
              variant="ghost"
              size="icon-lg"
              data-slot="picture-zoom"
              aria-label={closer ? "Zoom out" : "Zoom in"}
              onClick={() => stage.current?.zoom()}
            >
              {closer ? <ZoomOutIcon /> : <ZoomInIcon />}
            </Button>
            {copies && (
              <Button
                variant="ghost"
                size="icon-lg"
                aria-label={copied ? "Copied" : "Copy"}
                title="Copy"
                disabled={!isHere}
                onClick={copyPicture}
              >
                <IconSwap shown={copied ? "done" : "copy"} icons={{ copy: <CopyIcon />, done: <CheckIcon /> }} />
              </Button>
            )}
            <Button
              variant="ghost"
              size="icon-lg"
              aria-label={shares ? "Share" : "Save"}
              disabled={!picture.src || picture.isCopy}
              onClick={() => void saveFile({ src: picture.src!, name: picture.name })}
            >
              {shares ? <ShareIcon /> : <DownloadIcon />}
            </Button>
          </div>
        )}
      </div>
      <span ref={scale} data-slot="picture-scale" aria-hidden />
      {marking && marked && place && (
        <PictureMarks
          place={place}
          word={marked.word}
          onCancel={endMarking}
          onDone={(marks, wide) =>
            give(
              (img) => fileOfPicture(img, picture!.name, { marks, shown: wide }),
              (file, from) => marked.take(file, shown, from),
            )
          }
        />
      )}
      {!marking && picture && (compares || marked || onAdd) && (
        <div data-slot="picture-tools">
          {compares && (
            <Button
              variant="ghost"
              size="icon-lg"
              aria-label="Hold to see the picture before"
              aria-pressed={comparing}
              title="Hold to see the picture before (C)"
              onPointerDown={(event) => {
                event.currentTarget.setPointerCapture(event.pointerId)
                compare(true)
              }}
              onPointerUp={() => compare(false)}
              onPointerCancel={() => compare(false)}
              onContextMenu={(event) => event.preventDefault()}
              onKeyDown={(event) => event.key === " " && compare(true)}
              onKeyUp={(event) => event.key === " " && compare(false)}
              onBlur={() => comparing && compare(false)}
            >
              <SquareSplitHorizontalIcon />
            </Button>
          )}
          {marked && (
            <Button
              variant="ghost"
              size="icon-lg"
              aria-label="Draw on it"
              title="Draw on it"
              disabled={!isHere}
              onClick={beginMarking}
            >
              <PencilIcon />
            </Button>
          )}
          {onAdd && (
            <Button
              variant="ghost"
              size="icon-lg"
              aria-label="Add to Context"
              title="Add to Context"
              busy={adding}
              disabled={!isHere}
              onClick={() => {
                setAdding(true)
                void give((img) => fileOfPicture(img, picture.name), onAdd).finally(() => setAdding(false))
              }}
            >
              {!adding && <MessageSquarePlusIcon />}
            </Button>
          )}
        </div>
      )}
      {index > 0 && !marking && (
        <Button
          variant="secondary"
          size="icon-lg"
          data-slot="picture-turn"
          data-side="left"
          aria-label="Previous picture"
          onClick={() => stage.current?.turn(-1)}
        >
          <ChevronLeftIcon />
        </Button>
      )}
      {index >= 0 && index < pictures.length - 1 && !marking && (
        <Button
          variant="secondary"
          size="icon-lg"
          data-slot="picture-turn"
          data-side="right"
          aria-label="Next picture"
          onClick={() => stage.current?.turn(1)}
        >
          <ChevronRightIcon />
        </Button>
      )}
    </div>
  )
}
