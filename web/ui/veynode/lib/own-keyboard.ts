const LIFT = "--keyboard-inset"
const TYPED_IN = "textarea, [contenteditable], input:not([type=checkbox], [type=radio], [type=range], [type=button])"

/**
 * A dialog that opens over the keyboard of a field behind it. That keyboard goes as the dialog takes the focus, and
 * `--keyboard-inset` says so only once it is gone: the dialog would come in above it, and then drop to its place.
 * The same when a page of a dialog is turned away with the field in it: that has to have lost the focus by then.
 * So it takes no notice of a keyboard until a field of its own has the focus, or that one is gone.
 */
export function awaitOwnKeyboard(dialog: HTMLElement): () => void {
  const root = document.documentElement
  const at = document.activeElement
  if (!parseFloat(root.style.getPropertyValue(LIFT)) || (dialog.contains(at) && at?.matches(TYPED_IN))) return () => {}
  const stop = () => {
    gone.disconnect()
    dialog.removeEventListener("focusin", onFocus)
    dialog.style.removeProperty(LIFT)
  }
  const onFocus = ({ target }: FocusEvent) => {
    if (target instanceof Element && target.matches(TYPED_IN)) stop()
  }
  const gone = new MutationObserver(() => {
    if (!root.style.getPropertyValue(LIFT)) stop()
  })
  dialog.style.setProperty(LIFT, "0px")
  dialog.addEventListener("focusin", onFocus)
  gone.observe(root, { attributeFilter: ["style"] })
  return stop
}
