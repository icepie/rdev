import { type RefObject } from "react";
import { PanelResizeHandle } from "react-resizable-panels";
import { AgentRightPanel, type PanelDock } from "../../components/agent/right-panel";
import type { AutomationView } from "../../components/agent/automation";
import type { ChangesState, DiffState, FilePreviewState } from "../../components/agent/types";
import { cn } from "../../lib/utils";
import { PANEL_WIDTH_KEY, type OpenFileSignal } from "./constants";

export interface RightPanelSharedProps {
  automation: AutomationView | null;
  visible: boolean;
  changes: ChangesState | null;
  diffs: Record<string, DiffState>;
  connected: boolean;
  info: {
    device: string;
    cwd: string;
    branch: string;
    model: string;
    thread: string;
  };
  threadKey: string;
  fileStates: Record<string, FilePreviewState>;
  onRefresh: () => void;
  onRequestDiff: (path: string) => void;
  onRequestFile: (path: string) => void;
  onSearchFiles: (q: string) => Promise<string[]>;
  onAddToChat: (text: string) => void;
  onHide: () => void;
  openFileSignal: OpenFileSignal | null;
  panelFull: boolean;
  onSetDock: (dock: PanelDock) => void;
  onToggleFull: () => void;
}

export function AgentPanelResizeHandle({
  panelOpen,
  panelFull,
  verticalDock,
  panelDragging,
  panelWidthRef,
  onDraggingChange,
  ariaLabel,
}: {
  panelOpen: boolean;
  panelFull: boolean;
  verticalDock: boolean;
  panelDragging: boolean;
  panelWidthRef: RefObject<number>;
  onDraggingChange: (dragging: boolean) => void;
  ariaLabel: string;
}) {
  return (
    <PanelResizeHandle
      disabled={panelFull || !panelOpen}
      aria-label={ariaLabel}
      aria-hidden={!panelOpen}
      tabIndex={panelOpen ? 0 : -1}
      className="group relative z-[25] w-0 shrink-0 overflow-visible bg-transparent transition-[width,opacity,background-color] duration-[var(--panel-collapse-duration,220ms)]"
      onDragging={(dragging) => {
        onDraggingChange(dragging);
        if (!dragging) {
          localStorage.setItem(
            PANEL_WIDTH_KEY,
            String(Math.round((panelWidthRef.current ?? 50) * 100) / 100),
          );
        }
      }}
    >
      {verticalDock ? (
        <>
          <span className="absolute inset-x-0 top-1/2 h-4 -translate-y-1/2 cursor-row-resize touch-none bg-transparent pointer-coarse:h-8" />
          <span
            aria-hidden
            className={cn(
              "pointer-events-none absolute inset-x-0 top-full z-10 h-px transition-colors",
              panelDragging
                ? "bg-accent-foreground/50"
                : "bg-border-seam group-hover:bg-accent-foreground/35",
            )}
          />
        </>
      ) : (
        <>
          <span className="absolute inset-y-0 left-1/2 w-4 -translate-x-1/2 cursor-col-resize touch-none bg-transparent pointer-coarse:w-8" />
          <span
            aria-hidden
            className={cn(
              "pointer-events-none absolute inset-y-0 left-full z-10 w-px transition-colors",
              panelDragging
                ? "bg-accent-foreground/50"
                : "bg-border-seam group-hover:bg-accent-foreground/35",
            )}
          />
        </>
      )}
    </PanelResizeHandle>
  );
}

export function AgentCompactPanelShelf({
  panelOpen,
  panelTouched,
  routeBlocked,
  transitionsReady,
  rightPanelProps,
  onTouchStart,
  onTouchMove,
  onTouchEnd,
}: {
  panelOpen: boolean;
  panelTouched: boolean;
  routeBlocked: boolean;
  transitionsReady: boolean;
  rightPanelProps: RightPanelSharedProps;
  onTouchStart: (e: React.TouchEvent) => void;
  onTouchMove: (e: React.TouchEvent) => void;
  onTouchEnd: () => void;
}) {
  return (
    <div
      inert={!panelOpen || routeBlocked}
      className={cn(
        "fixed inset-y-0 right-0 z-30 w-full bg-background",
        transitionsReady
          ? panelOpen
            ? "[transition:translate_220ms_cubic-bezier(0.32,0.72,0,1),visibility_0s] motion-reduce:transition-none"
            : "[transition:translate_220ms_cubic-bezier(0.32,0.72,0,1),visibility_0s_220ms] motion-reduce:transition-none"
          : "transition-none",
        panelOpen && !routeBlocked
          ? "translate-x-0"
          : "invisible translate-x-full pointer-events-none",
      )}
      onTouchStart={onTouchStart}
      onTouchMove={onTouchMove}
      onTouchEnd={onTouchEnd}
    >
      {(panelTouched || panelOpen) && (
        <AgentRightPanel
          {...rightPanelProps}
          panelFull={undefined}
          onSetDock={undefined}
          onToggleFull={undefined}
          className="h-full w-full"
        />
      )}
    </div>
  );
}
