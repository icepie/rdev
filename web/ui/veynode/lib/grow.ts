/** `growSmoothly` of `grow-engine.ts`, got as the first dialog opens: no page waits for it. */
export function growSmoothly(dialog: HTMLElement): () => void {
  let end: (() => void) | undefined
  let over = false
  // Without it, as when the connection is gone, a dialog is at its new height at once.
  import("./grow-engine").then(
    (engine) => {
      if (!over) end = engine.growSmoothly(dialog)
    },
    () => {},
  )
  return () => {
    over = true
    end?.()
  }
}
