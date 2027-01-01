import { useEffect, useState } from "react"

import { toast } from "./toast"

const COPIED_MS = 2000

type Content = string | (() => ClipboardItem)

/** Copies something, and tells the person `failed` if it cannot: a page that did not come over HTTPS has no clipboard. */
export async function copyText(content: Content, failed = "Could not copy"): Promise<boolean> {
  try {
    // Nothing is waited for before it: a browser lets a page copy only in the press itself.
    await (typeof content === "string"
      ? navigator.clipboard.writeText(content)
      : navigator.clipboard.write([content()]))
    return true
  } catch {
    toast.error(failed)
    return false
  }
}

/** The same for a button that says for a moment that it did. */
export function useCopy(failed?: string): [copied: boolean, copy: (content: Content) => Promise<boolean>] {
  const [copied, setCopied] = useState(false)
  useEffect(() => {
    if (!copied) return
    const timer = setTimeout(() => setCopied(false), COPIED_MS)
    return () => clearTimeout(timer)
  }, [copied])
  const copy = async (content: Content) => {
    const isDone = await copyText(content, failed)
    if (isDone) setCopied(true)
    return isDone
  }
  return [copied, copy]
}
