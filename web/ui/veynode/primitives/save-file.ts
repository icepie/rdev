import { toast } from "./toast"

/**
 * Whether this file goes to the system's own sheet, where a phone also saves it. A computer saves it as a download, and
 * a phone does so with the kinds that its browser does not share, such as zip on Android. Without a name: a picture.
 */
export function sharesFile(name = "picture.png", type = "image/png"): boolean {
  if (typeof navigator.canShare !== "function" || !matchMedia("(pointer: coarse)").matches) return false
  // The browsers on Android say yes to every file here, and then refuse most kinds.
  if (/Android/.test(navigator.userAgent) && !/^(image|video|audio)\/|\/pdf$/.test(type)) return false
  return navigator.canShare({ files: [new File([], name, { type })] })
}

/** Has the person save a file: a video, a picture or any other. `src`: an address that this page can read. */
export async function saveFile({ src, name }: { src: string; name: string }): Promise<void> {
  try {
    const blob = await (await fetch(src)).blob()
    await keepFile(new File([blob], name, { type: blob.type }))
  } catch {
    failed()
  }
}

/** The same with one that is here already. Whether the person has it now: they may close the sheet. */
export async function keepFile(file: File): Promise<boolean> {
  const { name, type } = file
  try {
    if (!sharesFile(name, type)) return download(file)
    // The sheet only comes up right after a press. A large file was on its way for longer than that counts.
    const isLate = navigator.userActivation?.isActive === false
    if (!isLate) return await share(file)
    toast.offer("The file is here", "Share", () => void share(file).catch(failed), { sticker: "doc", detail: name })
    return false
  } catch {
    failed()
    return false
  }
}

const failed = () => toast.error("The file could not be saved", { sticker: "doc" })

/** Right after a press. */
async function share(file: File): Promise<boolean> {
  try {
    await navigator.share({ files: [file] })
    return true
  } catch (error) {
    const why = error instanceof DOMException ? error.name : undefined
    // Not this one, such as for its size. It can still be a download.
    if (why === "NotAllowedError") return download(file)
    // The person closed the sheet.
    if (why !== "AbortError") throw error
    return false
  }
}

function download(file: File): boolean {
  const url = URL.createObjectURL(file)
  const link = document.createElement("a")
  link.href = url
  link.download = file.name
  link.click()
  setTimeout(() => URL.revokeObjectURL(url), 60_000)
  return true
}
