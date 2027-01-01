import { Collapsible as CollapsiblePrimitive } from "@base-ui/react/collapsible"

import { ownSlot } from "../lib/own-slot"

function Collapsible({ ...props }: CollapsiblePrimitive.Root.Props) {
  return <CollapsiblePrimitive.Root data-slot="collapsible" {...props} />
}

/** To a screen reader it is no line that unfolds then, but one that leads to a dialog, and the Tab key stops at it. */
const TO_DIALOG = { "aria-haspopup": "dialog", "aria-expanded": undefined, tabIndex: 0 } as const

/** `dialog`: what it is about comes in a dialog, and the panel stays closed. */
function CollapsibleTrigger({
  dialog = false,
  ...props
}: CollapsiblePrimitive.Trigger.Props & { dialog?: boolean | undefined }) {
  return (
    <CollapsiblePrimitive.Trigger {...ownSlot("collapsible-trigger", props)} {...props} {...(dialog && TO_DIALOG)} />
  )
}

function CollapsibleContent({ ...props }: CollapsiblePrimitive.Panel.Props) {
  return <CollapsiblePrimitive.Panel data-slot="collapsible-content" {...props} />
}

export { Collapsible, CollapsibleTrigger, CollapsibleContent }
