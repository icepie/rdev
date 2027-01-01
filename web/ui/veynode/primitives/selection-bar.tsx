import { CopyIcon, ExternalLinkIcon, MessageSquarePlusIcon, MessagesSquareIcon, UnfoldVerticalIcon } from "lucide-react"
import type { CSSProperties } from "react"

import type { SelectedAt } from "../hooks/use-selected"
import { Button } from "./button"

/** How high it is, and the space between it and the text. */
const HEIGHT = 36
const GAP = 6

type SelectionBarProps = {
  at: SelectedAt
  /** It covers what it is in, and is not at the text. */
  isSeated?: boolean | undefined
  onCopy: () => void
  /** Without it there is no conversation. */
  onAdd?: (() => void) | undefined
  /** It is an address. */
  onOpen?: (() => void) | undefined
  /** Selects more around it. */
  onMore?: (() => void) | undefined
  /** Without it there is nowhere to ask on the side. */
  onAside?: (() => void) | undefined
}

/**
 * What to do with the text that is selected in a terminal, a file, a diff or a chat. It is under the text, or above it
 * where there is no room; for a finger in the corner, or in the place of the composer, as the browser's own menu is at the text.
 */
export function SelectionBar({ at, isSeated, onCopy, onAdd, onOpen, onMore, onAside }: SelectionBarProps) {
  const last = at.height - HEIGHT - GAP
  const [under, above] = [at.bottom + GAP, at.top - HEIGHT - GAP]
  const top = under <= last ? Math.max(GAP, under) : above >= GAP ? Math.min(above, last) : last
  return (
    <div
      role="toolbar"
      aria-label="Selected text"
      data-slot="selection-bar"
      data-seated={isSeated ? "" : undefined}
      style={{ "--top": `${top}px`, "--left": `${at.left}px` } as CSSProperties}
      // The text stays selected, and the terminal keeps the keyboard.
      onMouseDown={(event) => event.preventDefault()}
    >
      {onAdd && (
        <Button variant="ghost" size="sm" onClick={onAdd}>
          <MessageSquarePlusIcon /> Add to Context
        </Button>
      )}
      {onAside && (
        <Button variant="ghost" size="sm" onClick={onAside}>
          <MessagesSquareIcon /> Side chat
        </Button>
      )}
      {onOpen && (
        <Button variant="ghost" size="sm" onClick={onOpen}>
          <ExternalLinkIcon /> Open
        </Button>
      )}
      {onMore && (
        <Button variant="ghost" size="sm" aria-label="Select more" onClick={onMore}>
          <UnfoldVerticalIcon /> <span data-more-words="">More</span>
        </Button>
      )}
      <Button variant="ghost" size="sm" onClick={onCopy}>
        <CopyIcon /> Copy
      </Button>
    </div>
  )
}
