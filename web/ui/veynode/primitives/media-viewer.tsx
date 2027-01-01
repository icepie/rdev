import { XIcon } from "lucide-react"
import { type ReactNode, type SyntheticEvent, useEffect, useEffectEvent, useRef, useState } from "react"

import { Button } from "./button"

export type Media = {
  /** Undefined while it is on its way. */
  src: string | undefined
  kind: "video" | "audio"
  name: string
}

/** A video or a sound with the browser's own controls. `waiting`: in its place until it is here. */
export function MediaPlayer({
  src,
  kind,
  name,
  waiting,
  autoPlay,
  from,
  onTime,
  onFail,
}: Media & {
  waiting: ReactNode
  autoPlay?: boolean
  /** Where it begins, in seconds. */
  from?: number | undefined
  /** It is there now. At its end it is at 0 again. */
  onTime?: ((seconds: number) => void) | undefined
  /** It does not play, or not any further. Answers whether that is because the file did not come. */
  onFail?: ((src: string) => boolean) | undefined
}) {
  /** Of which address, and what is wrong with it. */
  const [found, setFound] = useState<{ src: string; is: "broken" | "blind" | "lost" }>()
  if (src === undefined) return <div data-slot="media-note">{waiting}</div>
  const is = found?.src === src ? found.is : undefined
  if (is === "lost")
    return (
      <div data-slot="media-note">
        <p>This file could not be loaded</p>
        <Button variant="outline" size="sm" className="mt-3" onClick={() => setFound(undefined)}>
          Try again
        </Button>
      </div>
    )
  if (is === "broken") return <div data-slot="media-note">This browser cannot play this file</div>
  const shared = {
    src,
    controls: true,
    // Safari may want a press first. Then its controls are there for one.
    autoPlay,
    "aria-label": name,
    onPlay: ({ currentTarget }: SyntheticEvent<HTMLMediaElement>) => pauseOthers(currentTarget),
    onTimeUpdate: ({ currentTarget }: SyntheticEvent<HTMLMediaElement>) =>
      onTime?.(currentTarget.ended ? 0 : currentTarget.currentTime),
    // Of one that comes in parts, the next may not.
    onError: ({ currentTarget: { error } }: SyntheticEvent<HTMLMediaElement>) => {
      const isLost = onFail?.(src) || error?.code === MediaError.MEDIA_ERR_NETWORK
      setFound({ src, is: isLost ? "lost" : "broken" })
    },
  }
  if (kind === "audio")
    return (
      <audio
        data-slot="media"
        {...shared}
        onLoadedMetadata={({ currentTarget }) => {
          if (from) currentTarget.currentTime = from
        }}
      />
    )
  return (
    <>
      <video
        data-slot="media"
        playsInline
        {...shared}
        // Without a moment to show, Safari draws nothing before it plays.
        src={autoPlay && !from ? src : `${src}#t=${from || 0.001}`}
        // Of a video whose pictures it does not know, a browser plays the sound.
        onLoadedMetadata={({ currentTarget }) => currentTarget.videoWidth === 0 && setFound({ src, is: "blind" })}
      />
      {is === "blind" && <div data-slot="media-note">This browser can only play the sound of this file</div>}
    </>
  )
}

/** Only one is heard at a time, wherever on the page the others are. */
function pauseOthers(playing: HTMLMediaElement): void {
  for (const other of document.querySelectorAll<HTMLMediaElement>('[data-slot="media"]'))
    if (other !== playing) other.pause()
}

/** A video or a sound on the whole screen, in the room of the picture viewer. */
export function MediaViewer({
  waiting,
  save,
  onClose,
  closing,
  onGone,
  ...media
}: Media & {
  waiting: ReactNode
  onFail?: ((src: string) => boolean) | undefined
  /** The button that saves it. */
  save?: ReactNode
  onClose: () => void
  /** Closed, and on its way off the screen. */
  closing: boolean
  onGone: () => void
}) {
  const { name } = media
  const root = useRef<HTMLDivElement>(null)
  useEffect(() => root.current?.focus({ preventScroll: true }), [])
  const gone = useEffectEvent(onGone)
  useEffect(() => {
    if (!closing) return
    // It is not heard any more once it is closed.
    root.current?.querySelector<HTMLMediaElement>("video, audio")?.pause()
    let left = false
    // The fade is in the styles, and there may be none.
    void Promise.allSettled(root.current?.getAnimations().map((fade) => fade.finished) ?? []).then(() => {
      if (!left) gone()
    })
    return () => void (left = true)
  }, [closing])
  return (
    <div
      ref={root}
      role="dialog"
      aria-modal="true"
      aria-label={name}
      tabIndex={-1}
      data-slot="picture-viewer"
      data-closing={closing ? "" : undefined}
      // White on black in both themes.
      className="dark"
      onKeyDown={(event) => {
        if (event.key !== "Escape") return
        event.preventDefault()
        onClose()
      }}
    >
      <div data-slot="media-stage" onClick={(event) => event.target === event.currentTarget && onClose()}>
        <MediaPlayer {...media} waiting={waiting} autoPlay />
      </div>
      <div data-slot="picture-bar">
        <Button variant="ghost" size="icon-lg" aria-label="Close" onClick={onClose}>
          <XIcon />
        </Button>
        <span className="min-w-0 truncate text-sm font-medium">{name}</span>
        <div>{save}</div>
      </div>
    </div>
  )
}
