"use client"

import { Toast } from "@base-ui/react/toast"
import { AlertCircle, CheckCircle2, XIcon } from "lucide-react"
import { type ComponentType, type PointerEvent, useEffect, useRef } from "react"

import { Progress } from "./progress"
import { Spinner } from "./spinner"
import { hear, manager, type Thing, type ThingColor, type ToastData, type Way } from "./toast"

function DefaultToastPicture({ failed }: { sticker: Thing | undefined; color?: ThingColor | undefined; failed: boolean }) {
  return failed ? (
    <AlertCircle className="size-4.5 shrink-0 text-[var(--failed)]" />
  ) : (
    <CheckCircle2 className="size-4.5 shrink-0 text-[var(--done)]" />
  )
}

type ToasterProps = {
  /** Optional custom icon/sticker renderer for toasts. */
  picture?: ComponentType<{ sticker: Thing | undefined; color?: ThingColor | undefined; failed: boolean }>
}

/** Shows what `toast` says, also what it said before this was there. */
export function Toaster({ picture = DefaultToastPicture }: ToasterProps) {
  // After the provider in it has begun to listen: effects run from the inside out.
  useEffect(hear, [])
  return (
    <Toast.Provider toastManager={manager}>
      <Toast.Portal>
        <Toast.Viewport
          data-slot="toaster"
          className="pointer-events-none fixed right-[max(1rem,var(--safe-right,0px))] left-[max(1rem,var(--safe-left,0px))] top-[calc(12px+var(--stack-safe-top,env(safe-area-inset-top,0px)))] z-(--layer-toast) mx-auto flex max-w-90 flex-col gap-2 outline-none"
        >
          <Toasts picture={picture} />
        </Toast.Viewport>
      </Toast.Portal>
    </Toast.Provider>
  )
}

/** A push takes 40px. A flick is shorter, but fast: this far at least, and this many px in a millisecond. */
const FLICK = { px: 16, speed: 0.3 }

function flickOf(x: number, y: number, ms: number): Way | undefined {
  const px = Math.max(Math.abs(x), Math.abs(y))
  if (px < FLICK.px || px / ms < FLICK.speed) return undefined
  if (Math.abs(x) > Math.abs(y)) return x < 0 ? "left" : "right"
  return y < 0 ? "up" : undefined
}

function Toasts({ picture: Picture = DefaultToastPicture }: ToasterProps) {
  const pressed = useRef<{ x: number; y: number; at: number }>(undefined)
  const press = ({ target, clientX: x, clientY: y, timeStamp: at }: PointerEvent) => {
    pressed.current = target instanceof Element && target.closest("button") ? undefined : { x, y, at }
  }
  const lift = (id: string, data: ToastData | undefined, { clientX, clientY, timeStamp }: PointerEvent) => {
    const from = pressed.current
    pressed.current = undefined
    const flicked = from && flickOf(clientX - from.x, clientY - from.y, timeStamp - from.at)
    if (!flicked) return
    manager.update(id, { data: { ...data, flicked } })
    manager.close(id)
  }
  return Toast.useToastManager<ToastData>().toasts.map((item) => (
    <Toast.Root
      key={item.id}
      toast={item}
      data-slot="toast"
      // Once it is gone nothing can be undone any more. That takes a push, and not one to the side by mistake.
      {...(item.type === "undo"
        ? { swipeDirection: "up" }
        : {
            swipeDirection: ["up", "left", "right"],
            "data-flicked": item.data?.flicked,
            onPointerDown: press,
            onPointerUp: (event: PointerEvent) => lift(item.id, item.data, event),
          })}
    >
      <Toast.Content data-slot="toast-content">
        <Picture sticker={item.data?.sticker} color={item.data?.color} failed={item.type === "error"} />
        <div data-slot="toast-words">
          <Toast.Title data-slot="toast-title" render={<p />} />
          {item.data?.share !== undefined && <Progress value={100 * item.data.share} aria-label="Progress" />}
          {/* Read aloud each time that it changes, it would never end. */}
          <Toast.Description data-slot="toast-detail" aria-hidden={item.data?.share !== undefined || undefined} />
        </div>
        {item.data?.isBusy && item.data.share === undefined && (
          <Spinner className="mr-1 flex-none text-muted-foreground" />
        )}
        {item.actionProps && <Toast.Action data-slot="toast-action" />}
        <Toast.Close data-slot="toast-close" aria-label="Close">
          <XIcon />
        </Toast.Close>
      </Toast.Content>
    </Toast.Root>
  ))
}
