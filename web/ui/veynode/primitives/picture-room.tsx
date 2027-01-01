import { cn } from "../lib/cn"
import { ImageOffIcon } from "lucide-react"
import { type ComponentProps, useState } from "react"

export type RoomPictureProps = Omit<ComponentProps<"img">, "alt" | "src" | "width" | "height"> & {
  alt: string
  /** How large it is, in whole px. The room has this shape, and is as large as far as there is space. */
  size: { width: number; height: number }
  /** Undefined while it is on its way. */
  src?: string | undefined
  /** Why there is none to see, in a few words. */
  broken?: string | undefined
}

/**
 * A picture in a room of its own, which is there before it. So nothing around it moves, whether it is on its way, there,
 * or does not come at all.
 */
export function RoomPicture({ src, alt, size, broken, className, onLoad, onError, ...img }: RoomPictureProps) {
  const [loaded, setLoaded] = useState(false)
  /** The address that nothing could be drawn from. */
  const [failed, setFailed] = useState<string>()
  const why = broken ?? (src !== undefined && src === failed ? "Cannot be shown" : undefined)
  return (
    <span data-slot="picture-room" className={className}>
      {/* Nothing is on it. It takes the space that the picture would, by the browser's own rules, also in a table. */}
      <canvas aria-hidden width={size.width} height={size.height} />
      {why !== undefined ? (
        <BrokenPicture name={alt} why={why} />
      ) : (
        <>
          {!loaded && <span data-slot="skeleton" data-tile-skeleton="" className="animate-pulse bg-muted" />}
          {src !== undefined && (
            <img
              {...img}
              src={src}
              alt={loaded ? alt : ""}
              onLoad={(event) => {
                setLoaded(true)
                onLoad?.(event)
              }}
              onError={(event) => {
                setFailed(src)
                onError?.(event)
              }}
            />
          )}
        </>
      )}
    </span>
  )
}

/** In the place of a picture that cannot be seen: in the middle of its room, or without one a line by itself. */
export function BrokenPicture({ name, why, className }: { name: string; why: string; className?: string }) {
  return (
    <span data-slot="picture-broken" className={cn("text-muted-foreground", className)} title={`${name}: ${why}`}>
      <span>
        <ImageOffIcon className="size-5 flex-none" />
        <span>
          <span className="truncate text-sm text-foreground">{name}</span>
          <span className="truncate text-xs">{why}</span>
        </span>
      </span>
    </span>
  )
}
