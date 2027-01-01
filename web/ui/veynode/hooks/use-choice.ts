import { type KeyboardEvent, useId, useState } from "react"

/**
 * Which row of a list the keys are at, while the focus stays in the field over it. By itself it is the first one, or none
 * with `beginsAtFirst` off: then the first arrow goes there. A row that is gone gives its place to the first.
 */
export function useChoice(ids: readonly string[], beginsAtFirst = true) {
  const listId = useId()
  const [at, setAt] = useState<string>()
  const found = at === undefined ? -1 : ids.indexOf(at)
  const index = found < 0 && beginsAtFirst && ids.length > 0 ? 0 : found
  const chosen = ids[index]
  /** For the element with `role="option"`. */
  const optionId = (id: string) => `${listId}-${id.replace(/\s/g, "_")}`
  return {
    chosen,
    index,
    choose: setAt,
    listId,
    optionId,
    /** Up and down, from the last one to the first again. Gives the one it is at then; undefined for all other keys. */
    step: (event: KeyboardEvent): string | undefined => {
      const by = event.key === "ArrowDown" ? 1 : event.key === "ArrowUp" ? -1 : 0
      const { shiftKey, altKey, ctrlKey, metaKey } = event
      if (by === 0 || ids.length === 0 || shiftKey || altKey || ctrlKey || metaKey) return undefined
      // The arrows of an input method go through its own words.
      if (event.nativeEvent.isComposing || event.keyCode === 229) return undefined
      event.preventDefault()
      const next = ids[index < 0 ? (by > 0 ? 0 : ids.length - 1) : (index + by + ids.length) % ids.length]!
      setAt(next)
      return next
    },
    /** This is how a screen reader hears in the field what the arrows choose. */
    field:
      chosen === undefined
        ? {}
        : ({
            "aria-autocomplete": "list",
            "aria-haspopup": "listbox",
            "aria-controls": listId,
            "aria-activedescendant": optionId(chosen),
          } as const),
  }
}
