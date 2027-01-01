import { Toast } from "@base-ui/react/toast"

type ComputerFormThing = "laptop" | "desktop" | "mini" | "server" | "cloud"
type ComputerSystemThing = "mac" | "windows" | "linux" | "any"

/** The things a toast can be about, each the name of a sticker. A computer may have been given any of an icon's. */
export type Thing =
  | `${ComputerFormThing}-${ComputerSystemThing}`
  | "apple"
  | "archive"
  | "book"
  | "bug"
  | "calendar"
  | "cards"
  | "chart"
  | "cloud"
  | "cpu"
  | "doc"
  | "film"
  | "flask"
  | "folder"
  | "gamepad"
  | "gauge"
  | "laptop"
  | "mac-mini"
  | "mac-studio"
  | "macbook-air"
  | "macbook-pro"
  | "mini"
  | "monitor"
  | "palette"
  | "phone"
  | "picture"
  | "rocket"
  | "server"
  | "shield"
  | "table"
  | "terminal"
  | "vm"
  | "wrench"

/** Sticker color names that a toast's sticker may carry. */
export type ThingColor =
  | "blue"
  | "teal"
  | "green"
  | "yellow"
  | "orange"
  | "pink"
  | "purple"
  | "black"
  | "steel"
  | "slate"
  | "sage"
  | "mauve"
  | "lagoon"
  | "clay"
  | "sand"

/** `detail`: a second line, such as the name of the thing. */
type ToastAbout = { sticker?: Thing | undefined; color?: ThingColor | undefined; detail?: string | undefined }

export type Way = "up" | "left" | "right"

/** `flicked`: where a finger has just sent it. `isBusy`: what it says still goes on. `share`: how far that is, up to 1. */
export type ToastData = Pick<ToastAbout, "sticker" | "color"> & { flicked?: Way; isBusy?: boolean; share?: number }

export const manager = Toast.createToastManager<ToastData>()

/** What was said before there was a `Toaster`, whose code comes after an app's first script. Undefined once there is one. */
let unheard: (() => void)[] | undefined = []
const tell = (say: () => void) => void (unheard ? unheard.push(say) : say())

/** The `Toaster` is there. */
export function hear(): void {
  const all = unheard
  unheard = undefined
  all?.forEach((say) => say())
}

let count = 0
const add = (options: Parameters<typeof manager.add<ToastData>>[0]): string => {
  const id = options.id ?? `toast ${++count}`
  tell(() => manager.add({ ...options, id }))
  return id
}
const close = (id: string) => tell(() => manager.close(id))

/** Those that say what went wrong, by their ids. */
const errors = new Set<string>()

/** What went wrong, and in the line below what can be done about it. */
const sentencesOf = (message: string) => /^(.+?)\. (?=[A-Z])(.+)$/s.exec(message)?.slice(1) ?? [message]

/** How long something can be taken back. It waits under the pointer. */
const UNDO_MS = 5000

/** Says for a moment what the person has to know but need not answer. The app has one `Toaster`. */
export const toast = {
  /**
   * Said again while it is still there, it stays longer and does not stand there twice. Without a `detail`, that is
   * what comes after the first sentence.
   */
  error: (message: string, { sticker, color, detail }: ToastAbout = {}) => {
    const [title, description] = detail === undefined ? sentencesOf(message) : [message, detail]
    const id = `${message} ${detail}`
    errors.add(id)
    const onClose = () => errors.delete(id)
    add({ id, title, description, type: "error", priority: "high", onClose, data: { sticker, color } })
  },
  /** What went wrong is right now. */
  clearErrors: () => errors.forEach((id) => close(id)),
  /** Something they asked for is done, and nothing on the page shows it. */
  done: (title: string, { sticker, color, detail }: ToastAbout = {}) => {
    add({ id: `${title} ${detail}`, title, description: detail, data: { sticker, color } })
  },
  /** Something the person may want done, with the button that does it. */
  offer: (title: string, label: string, onClick: () => void, { sticker, color, detail }: ToastAbout = {}) => {
    const id = `${title} ${detail}`
    const done = () => {
      close(id)
      onClick()
    }
    const actionProps = { children: label, onClick: done }
    add({ id, title, description: detail, timeout: 15_000, actionProps, data: { sticker, color } })
  },
  /** Something goes on: it stays until the function that comes back is called, or the person sends it away. */
  busy: (title: string, { sticker, color, detail }: ToastAbout = {}) => {
    const id = add({ title, description: detail, timeout: 0, data: { sticker, color, isBusy: true } })
    return () => close(id)
  },
  /** The same, where it may take long: `tell` says how far it is, in place of the `detail`. */
  going: (title: string, { sticker, color, detail }: ToastAbout = {}) => {
    const id = add({ title, description: detail, timeout: 0, data: { sticker, color, isBusy: true } })
    return {
      tell: (share: number, words: string) =>
        tell(() => manager.update(id, { description: words, data: { sticker, color, isBusy: true, share } })),
      end: () => close(id),
    }
  },
  /**
   * Something is gone, and can still be brought back. `onClose`: the time for that is over, or it was. The function that
   * comes back ends it before.
   */
  undo: (title: string, onUndo: () => void, onClose: () => void, { sticker, color, detail }: ToastAbout = {}) => {
    const undo = () => {
      onUndo()
      close(id)
    }
    const id = add({
      title,
      description: detail,
      type: "undo",
      timeout: UNDO_MS,
      onClose,
      actionProps: { children: "Undo", onClick: undo },
      data: { sticker, color },
    })
    return () => close(id)
  },
}
