/** Whether the Tab key was the last that the person did here. */
let isTab = false
if (typeof document !== "undefined") {
  document.addEventListener("keydown", ({ key }) => (isTab = key === "Tab"), { capture: true })
  document.addEventListener("pointerdown", () => (isTab = false), { capture: true })
  // A browser that comes back to the front draws the ring around what was pressed last, if a key was used meanwhile, such
  // as that of a screenshot. The ring is for whoever moves by the keyboard.
  const { dataset } = document.documentElement
  document.addEventListener("pointerdown", () => (dataset.pressed = ""), { capture: true })
  document.addEventListener(
    "keydown",
    ({ key, metaKey, ctrlKey, altKey }) => {
      if (!(metaKey || ctrlKey || altKey || key === "Shift")) delete dataset.pressed
    },
    { capture: true },
  )
}

/**
 * For a field that has just got the focus. A browser takes each one for reached by the keyboard, also one that was pressed,
 * where the cursor says enough: the ring is only for the Tab key.
 */
export function markByTab(field: HTMLElement): void {
  field.toggleAttribute("data-by-tab", isTab)
}
