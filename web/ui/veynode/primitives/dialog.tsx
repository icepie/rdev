"use client"

import * as React from "react"
import { Dialog as DialogPrimitive } from "@base-ui/react/dialog"
import type { Drawer as DrawerPrimitive } from "@base-ui/react/drawer"
import { cn } from "../lib/cn"
import { createPortal } from "react-dom"

import { useBackCloses } from "../hooks/use-close-request"
import { useIsMobile } from "../hooks/use-mobile"
import { Button } from "./button"
import { Drawer, DrawerPanel } from "./drawer"
import { CheckIcon, XIcon } from "lucide-react"
import { growSmoothly } from "../lib/grow"
import { awaitOwnKeyboard } from "../lib/own-keyboard"
import { ownSlot } from "../lib/own-slot"
import { pullUp } from "../lib/pull-up"

type DialogProps = Omit<
  DrawerPrimitive.Root.Props,
  "swipeDirection" | "snapPoints" | "snapPoint" | "defaultSnapPoint" | "onSnapPointChange" | "snapToSequentialPoints"
> & {
  /** It only asks: one question, or one short field. On a phone it is then a card in the middle, as an alert of iOS. */
  alert?: boolean | undefined
  /** Whether it is open stands in the address: Back closes it by itself. */
  inHistory?: boolean | undefined
}

/** Whether it only asks, by its `alert`. */
const AsksContext = React.createContext(false)
/**
 * Its shape on a phone, for what is in it. In a window on a wide screen it is neither. `sheet`: null until it is in the
 * page, which is after what is in it.
 */
const ShapeContext = React.createContext<{ alert: boolean; sheet: HTMLElement | null | undefined }>({
  alert: false,
  sheet: undefined,
})

/**
 * On a phone a sheet from the bottom, or with `alert` a card in the middle, on a wide screen a window there. Base UI
 * builds all on one root, so whoever uses it writes it once, and only the content differs.
 */
function Dialog({ alert = false, inHistory = false, ...props }: DialogProps) {
  const isMobile = useIsMobile()
  // An alert waits for an answer: a tap beside it is none.
  return (
    <AsksContext value={alert}>
      <Drawer
        {...(alert && isMobile && { disablePointerDismissal: true })}
        {...props}
        {...useBackCloses(props, inHistory)}
      />
    </AsksContext>
  )
}

function DialogTrigger({ ...props }: DialogPrimitive.Trigger.Props) {
  return <DialogPrimitive.Trigger {...ownSlot("dialog-trigger", props)} {...props} />
}

function DialogPortal({ ...props }: DialogPrimitive.Portal.Props) {
  return <DialogPrimitive.Portal data-slot="dialog-portal" {...props} />
}

function DialogOverlay({ className, ...props }: DialogPrimitive.Backdrop.Props) {
  return (
    <DialogPrimitive.Backdrop
      data-slot="dialog-overlay"
      className={cn(
        "fixed inset-0 isolate z-50 bg-black/30 duration-100 data-open:animate-in data-open:fade-in-0 data-closed:animate-out data-closed:fade-out-0",
        className,
      )}
      {...props}
    />
  )
}

type DialogContentProps = Omit<DialogPrimitive.Popup.Props, "className" | "style" | "render"> & {
  className?: string
  showCloseButton?: boolean
}

function DialogContent(props: DialogContentProps) {
  return (
    <DialogPortal>
      <DialogPanel {...props} />
    </DialogPortal>
  )
}

/**
 * Mounted while the dialog is open, so the shape is chosen as it opens and kept: turning the phone does not
 * swap the panel, which would lose what has been typed in it.
 */
function DialogPanel({ ref, className, children, showCloseButton = true, ...props }: DialogContentProps) {
  const isMobile = useIsMobile()
  const asks = React.use(AsksContext)
  const [shape] = React.useState(() => (!isMobile ? "window" : asks ? "alert" : "sheet"))
  const popup = React.useRef<HTMLDivElement>(null)
  React.useImperativeHandle(ref, () => popup.current!, [])
  React.useLayoutEffect(() => (shape === "sheet" ? undefined : awaitOwnKeyboard(popup.current!)), [shape]) // a sheet does so itself
  React.useLayoutEffect(() => growSmoothly(popup.current!), [])
  React.useLayoutEffect(() => (shape === "sheet" ? pullUp(popup.current!) : undefined), [shape])
  const [sheet, setSheet] = React.useState<HTMLElement | null>(null)
  React.useLayoutEffect(() => setSheet(popup.current), [])
  const about = React.useMemo(
    () => ({ alert: shape === "alert", sheet: shape === "sheet" ? sheet : undefined }),
    [shape, sheet],
  )
  const closeButton = showCloseButton && (
    <DialogPrimitive.Close
      render={
        <Button
          variant="ghost"
          data-corner=""
          className="absolute top-4 right-4 bg-secondary [--control:28px] after:absolute after:-inset-2.5"
          size="icon-sm"
        />
      }
    >
      <XIcon />
      <span className="sr-only">Close</span>
    </DialogPrimitive.Close>
  )
  if (shape === "sheet")
    return (
      <DrawerPanel ref={popup} data-dialog="" {...props}>
        <div
          data-slot="dialog-body"
          data-dialog-body=""
          className={cn(
            // What scrolls up to the handle fades out there. Where a browser cannot tie that to the scrolling, the
            // fade is always there, and no taller than the space above the title.
            "min-h-0 scroll-fade-t overflow-y-auto overscroll-contain [--scroll-fade-reveal:2rem] [--scroll-fade-t-size:1rem] supports-[animation-timeline:scroll()]:[--scroll-fade-t-size:2.5rem]",
            "grid gap-6 px-(--dialog-side) pt-3.5 pb-(--dialog-foot) text-sm",
            className,
          )}
        >
          <ShapeContext value={about}>{children}</ShapeContext>
        </div>
        {closeButton}
      </DrawerPanel>
    )
  return (
    <>
      <DialogOverlay />
      <DialogPrimitive.Popup
        ref={popup}
        data-slot="dialog-content"
        data-popup=""
        data-alert={shape === "alert" ? "" : undefined}
        {...(shape === "alert" && { role: "alertdialog" })}
        className={cn(
          "fixed top-1/2 left-1/2 z-50 grid w-full max-w-[calc(100%-2rem)] -translate-x-1/2 -translate-y-1/2 gap-6 rounded-3xl bg-popover p-6 text-sm text-popover-foreground outline-none sm:max-w-md data-open:animate-in data-open:fade-in-0 data-open:zoom-in-95 data-closed:animate-out data-closed:fade-out-0 data-closed:zoom-out-95",
          className,
        )}
        // With fingers alone a field would bring up the keyboard, over what the person came to see. As in a sheet.
        initialFocus={() => matchMedia("(any-hover: hover)").matches || popup.current}
        {...props}
      >
        <ShapeContext value={about}>{children}</ShapeContext>
        {closeButton}
      </DialogPrimitive.Popup>
    </>
  )
}

/**
 * What scrolls in a dialog while the rest stays, such as a list under a field. It reaches the dialog's edges, and its
 * content is as far from them as all else. The dialog gives it its height, or it has one of its own. On a phone one that
 * is longer opens half as high as the screen, and is pulled up. With `data-tall`, for one under a field, the dialog is as
 * high as it can be from the start, and the keyboard lies over the end of the list.
 *
 * A height that it has only in a window goes by `in-data-[slot=dialog-content]:` and not by `md:`: an iPad that is
 * turned keeps the shape and not the width.
 */
function DialogScroll({ className, ...props }: React.ComponentProps<"div">) {
  return (
    <div
      data-slot="dialog-scroll"
      data-dialog-scroll=""
      className={cn(
        "-mx-(--dialog-side) -mb-(--dialog-foot) min-h-0 overflow-y-auto overscroll-contain px-(--dialog-side) pb-(--dialog-foot)",
        // What scrolls up fades out at its top, only once it does.
        "[--scroll-fade-reveal:1rem] [--scroll-fade-t-size:1rem] supports-[animation-timeline:scroll()]:scroll-fade-t",
        className,
      )}
      {...props}
    />
  )
}

function DialogHeader({ className, ...props }: React.ComponentProps<"div">) {
  return <div data-slot="dialog-header" className={cn("flex flex-col gap-1.5", className)} {...props} />
}

function DialogFooter({ className, ...props }: React.ComponentProps<"div">) {
  return (
    <div
      data-slot="dialog-footer"
      data-dialog-footer=""
      className={cn("flex flex-col-reverse gap-2 sm:flex-row sm:justify-end", className)}
      {...props}
    />
  )
}

/** The foot of a dialog that asks: Cancel, and beside it the verb. Cancel is the way out, so there is no close button. */
function DialogAnswers({ children }: { children: React.ReactNode }) {
  return (
    <div data-slot="dialog-answers" className="grid grid-cols-2 gap-2">
      <DialogPrimitive.Close render={<Button variant="outline" size="lg" />}>Cancel</DialogPrimitive.Close>
      {children}
    </div>
  )
}

type DialogSaveProps = Omit<React.ComponentProps<typeof Button>, "children" | "size" | "variant"> & {
  /** What it does, in a word: Save, Add. */
  children: string
}

/**
 * What keeps what was written in a dialog: a button under it, on a phone a tick in the corner across from the way out,
 * which the keyboard never covers. Only for that: what does something else says so in words, on a `Button`. Without an
 * `onClick` it sends the form it is in.
 */
function DialogSave({ children, onClick, ...props }: DialogSaveProps) {
  const { sheet } = React.use(ShapeContext)
  const place = React.useRef<HTMLSpanElement>(null)
  if (sheet === undefined)
    return (
      <Button type={onClick ? "button" : "submit"} size="lg" onClick={onClick} {...props}>
        {children}
      </Button>
    )
  return (
    <span ref={place} hidden>
      {/* Return sends a form with several fields only if there is such a button in it. */}
      {!onClick && <button type="submit" tabIndex={-1} disabled={props.disabled || props.busy} />}
      {sheet &&
        createPortal(
          <Button
            data-corner="end"
            size="icon-lg"
            aria-label={children}
            onClick={onClick ?? (() => place.current?.closest("form")?.requestSubmit())}
            {...props}
          >
            <CheckIcon />
          </Button>,
          sheet,
        )}
    </span>
  )
}

/** Whether this is in an alert on a phone, which needs its Cancel. */
const useInAlert = (): boolean => React.use(ShapeContext).alert

function DialogTitle({ className, ...props }: DialogPrimitive.Title.Props) {
  return (
    <DialogPrimitive.Title
      data-slot="dialog-title"
      className={cn("font-heading text-base leading-normal font-medium", className)}
      {...props}
    />
  )
}

function DialogDescription({ className, ...props }: DialogPrimitive.Description.Props) {
  return (
    <DialogPrimitive.Description
      data-slot="dialog-description"
      className={cn(
        "text-sm text-muted-foreground *:[a]:underline *:[a]:underline-offset-3 *:[a]:hover:text-foreground",
        className,
      )}
      {...props}
    />
  )
}

export {
  Dialog,
  DialogAnswers,
  DialogContent,
  DialogDescription,
  DialogFooter,
  DialogHeader,
  DialogSave,
  DialogScroll,
  DialogTitle,
  DialogTrigger,
  useInAlert,
}
