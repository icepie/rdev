import { ContextMenu as ContextMenuPrimitive } from "@base-ui/react/context-menu"

import { useBackCloses } from "../hooks/use-close-request"
import { ownSlot } from "../lib/own-slot"

/** A menu on right click or long press. What is in it is a dropdown menu's: `DropdownMenuContent` and its items. */
function ContextMenu({ ...props }: ContextMenuPrimitive.Root.Props) {
  return <ContextMenuPrimitive.Root {...props} {...useBackCloses(props)} />
}

function ContextMenuTrigger({ ...props }: ContextMenuPrimitive.Trigger.Props) {
  return <ContextMenuPrimitive.Trigger {...ownSlot("context-menu-trigger", props)} {...props} />
}

export { ContextMenu, ContextMenuTrigger }
