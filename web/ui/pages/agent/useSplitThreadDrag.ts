import {
  useCallback,
  useRef,
  useState,
  type Dispatch,
  type MutableRefObject,
  type PointerEvent as ReactPointerEvent,
  type SetStateAction,
} from "react";
import {
  countPanes,
  findPane,
  listPanes,
  MAX_PANES,
  replacePaneThread,
  setFocus,
  splitPane,
  type SplitLayout,
} from "../../lib/split-layout";
import {
  decideThreadDrop,
  ENGAGE_DISTANCE_PX,
  pickZone,
  type Rect,
  type SplitZone,
} from "../../lib/split-drag";
import type { DragState, DropHoverState } from "./constants";

/* Thread drag (sidebar → pane split/drop): press engages after
 * ENGAGE_DISTANCE_PX, then a ghost follows the pointer and the hovered
 * pane shows its zone highlight. */
export function useSplitThreadDrag({
  device,
  threadRef,
  layoutRef,
  setLayoutState,
  navigateThread,
}: {
  device: string;
  threadRef: MutableRefObject<string>;
  layoutRef: MutableRefObject<SplitLayout>;
  setLayoutState: Dispatch<SetStateAction<SplitLayout>>;
  navigateThread: (targetDevice: string, targetThread?: string) => void;
}) {
  const [drag, setDrag] = useState<DragState | null>(null);
  const [dropHover, setDropHover] = useState<DropHoverState | null>(null);
  const dropHoverRef = useRef<DropHoverState | null>(null);
  const dragSessionRef = useRef<{
    id: string;
    title: string;
    startX: number;
    startY: number;
    engaged: boolean;
  } | null>(null);
  const suppressClickRef = useRef(false);

  /* The pane currently showing a thread (null-threadId panes resolve to
   * the conn current). */
  const paneShowing = useCallback(
    (l: SplitLayout, tid: string) => {
      const cur = threadRef.current;
      return listPanes(l.root).find((p) => (p.threadId ?? cur) === tid) ?? null;
    },
    [threadRef],
  );

  /* bb decideThreadDrop: center → replace, edge → split (replace at the
   * pane cap), already-open → focus its pane. */
  const applyDrop = useCallback(
    (paneId: string, zone: SplitZone, threadId: string) => {
      const l = layoutRef.current;
      const already = paneShowing(l, threadId) !== null;
      const decision = decideThreadDrop({
        zone,
        threadAlreadyOpen: already,
        atMaxPanes: countPanes(l.root) >= MAX_PANES,
      });
      if (decision.kind === "focus") {
        const existing = paneShowing(l, threadId);
        if (existing) setLayoutState(setFocus(l, existing.paneId));
        return;
      }
      const target = findPane(l.root, paneId);
      if (!target) return;
      if (decision.kind === "replace") {
        if (target.threadId === null) {
          /* The following pane stays bound to the conn current: drive it
           * with switch_thread instead of pinning a thread id. */
          if (threadId !== threadRef.current) {
            navigateThread(device, threadId);
          }
          setLayoutState(setFocus(l, paneId));
        } else if (target.threadId !== threadId) {
          setLayoutState(replacePaneThread(l, paneId, threadId));
        }
        return;
      }
      if (decision.kind === "split") {
        setLayoutState(splitPane(l, paneId, decision.side, threadId));
      }
    },
    [paneShowing, navigateThread, device, layoutRef, setLayoutState, threadRef],
  );
  const applyDropRef = useRef(applyDrop);
  applyDropRef.current = applyDrop;

  const clearDrag = useCallback(() => {
    window.removeEventListener("pointermove", onDragMoveRef.current);
    window.removeEventListener("keydown", onDragKeyRef.current);
    dragSessionRef.current = null;
    dropHoverRef.current = null;
    setDrag(null);
    setDropHover(null);
  }, []);

  const onDragMove = useCallback((e: PointerEvent) => {
    const s = dragSessionRef.current;
    if (!s) return;
    if (!s.engaged) {
      if (Math.hypot(e.clientX - s.startX, e.clientY - s.startY) < ENGAGE_DISTANCE_PX) {
        return;
      }
      s.engaged = true;
      suppressClickRef.current = true;
    }
    setDrag({ id: s.id, title: s.title, x: e.clientX, y: e.clientY });
    const el = document.elementFromPoint(e.clientX, e.clientY)?.closest("[data-pane-id]");
    const paneId = el?.getAttribute("data-pane-id") ?? null;
    if (el && paneId) {
      const r = el.getBoundingClientRect();
      const rect: Rect = { x: r.x, y: r.y, width: r.width, height: r.height };
      const hover = { paneId, zone: pickZone(rect, e.clientX, e.clientY), rect };
      dropHoverRef.current = hover;
      setDropHover(hover);
    } else {
      dropHoverRef.current = null;
      setDropHover(null);
    }
  }, []);
  const onDragMoveRef = useRef(onDragMove);
  onDragMoveRef.current = onDragMove;

  const onDragKey = useCallback(
    (e: KeyboardEvent) => {
      if (e.key === "Escape") clearDrag();
    },
    [clearDrag],
  );
  const onDragKeyRef = useRef(onDragKey);
  onDragKeyRef.current = onDragKey;

  const onDragUp = useCallback(() => {
    const s = dragSessionRef.current;
    const hover = dropHoverRef.current;
    clearDrag();
    if (s?.engaged && hover) {
      applyDropRef.current(hover.paneId, hover.zone, s.id);
    }
  }, [clearDrag]);

  /* Only same-device rows can drop into panes (one WS per device). */
  const onRowPointerDown = useCallback(
    (row: { id: string; title: string; rowDevice: string }) =>
      (e: ReactPointerEvent) => {
        if (e.button !== 0 || row.rowDevice !== device) return;
        dragSessionRef.current = {
          id: row.id,
          title: row.title,
          startX: e.clientX,
          startY: e.clientY,
          engaged: false,
        };
        window.addEventListener("pointermove", onDragMoveRef.current);
        window.addEventListener("pointerup", onDragUp, { once: true });
        window.addEventListener("keydown", onDragKeyRef.current);
      },
    [device, onDragUp],
  );

  return {
    drag,
    dropHover,
    suppressClickRef,
    onRowPointerDown,
  };
}
