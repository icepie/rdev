import { zoneBox } from "../../lib/split-drag";
import { Icon } from "../../components/icon";
import type { DragState, DropHoverState } from "./constants";

/* Thread drag: bb DragGhost follows the pointer; the hovered pane shows its
 * drop zone highlight. */
export function AgentDragOverlays({
  drag,
  dropHover,
}: {
  drag: DragState | null;
  dropHover: DropHoverState | null;
}) {
  return (
    <>
      {drag && (
        <div
          className="pointer-events-none fixed z-50 flex max-w-64 items-center gap-2 rounded-md border border-border bg-background px-3 py-2 text-sm text-foreground shadow-lift"
          style={{ left: drag.x + 12, top: drag.y + 8 }}
        >
          <Icon name="MessageSquare" className="size-4 shrink-0 text-muted-foreground" />
          <span className="truncate">{drag.title}</span>
        </div>
      )}
      {drag && dropHover && (
        <div
          className="pointer-events-none fixed z-40 rounded-md bg-accent/50 ring-1 ring-accent-foreground/40"
          style={(() => {
            const b = zoneBox(dropHover.rect, dropHover.zone);
            return { left: b.x, top: b.y, width: b.width, height: b.height };
          })()}
        />
      )}
    </>
  );
}
