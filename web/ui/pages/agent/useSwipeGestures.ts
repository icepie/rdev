import { useRef, type MutableRefObject, type TouchEvent } from "react";
import { PANEL_OPEN_KEY } from "./constants";

/* Mobile swipe gestures for opening/closing the sidebar drawer and compact
 * right-panel shelf. Vertical-dominant moves are ignored (bb threshold 12px). */
export function useSwipeGestures({
  device,
  threadRef,
  sidebarOpen,
  panelOpen,
  setSidebarOpen,
  setPanelOpen,
  dismissedAutomationPanelsRef,
}: {
  device: string;
  threadRef: MutableRefObject<string>;
  sidebarOpen: boolean;
  panelOpen: boolean;
  setSidebarOpen: (open: boolean) => void;
  setPanelOpen: (open: boolean) => void;
  dismissedAutomationPanelsRef: MutableRefObject<Set<string>>;
}) {
  const sidebarSwipeRef = useRef<{ x: number; y: number } | null>(null);
  const onInsetTouchStart = (e: TouchEvent) => {
    if (window.matchMedia("(min-width: 768px)").matches) return;
    const t = e.touches[0];
    sidebarSwipeRef.current = { x: t.clientX, y: t.clientY };
  };
  const onInsetTouchMove = (e: TouchEvent) => {
    const s = sidebarSwipeRef.current;
    if (!s) return;
    const t = e.touches[0];
    const dx = t.clientX - s.x;
    const dy = t.clientY - s.y;
    if (Math.abs(dx) < 12 && Math.abs(dy) < 12) return;
    sidebarSwipeRef.current = null;
    if (Math.abs(dy) > Math.abs(dx)) return;
    if (!sidebarOpen && !panelOpen && s.x <= 72 && dx > 48) {
      setSidebarOpen(true);
    } else if (!sidebarOpen && !panelOpen && s.x >= window.innerWidth - 72 && dx < -48) {
      /* bb CompactSecondaryPanelShelf: right-edge drag opens the shelf. */
      localStorage.setItem(PANEL_OPEN_KEY, "1");
      setPanelOpen(true);
    } else if (sidebarOpen && dx < -48) {
      setSidebarOpen(false);
    }
  };
  const onInsetTouchEnd = () => {
    sidebarSwipeRef.current = null;
  };

  /* bb shelf dismiss: drag right on the open right panel closes it. */
  const panelSwipeRef = useRef<{ x: number; y: number } | null>(null);
  const onPanelTouchStart = (e: TouchEvent) => {
    const t = e.touches[0];
    panelSwipeRef.current = { x: t.clientX, y: t.clientY };
  };
  const onPanelTouchMove = (e: TouchEvent) => {
    const s = panelSwipeRef.current;
    if (!s) return;
    const t = e.touches[0];
    const dx = t.clientX - s.x;
    const dy = t.clientY - s.y;
    if (Math.abs(dx) < 12 && Math.abs(dy) < 12) return;
    panelSwipeRef.current = null;
    if (Math.abs(dy) > Math.abs(dx)) return;
    if (dx > 48) {
      dismissedAutomationPanelsRef.current.add(JSON.stringify([device, threadRef.current]));
      localStorage.setItem(PANEL_OPEN_KEY, "0");
      setPanelOpen(false);
    }
  };
  const onPanelTouchEnd = () => {
    panelSwipeRef.current = null;
  };

  return {
    onInsetTouchStart,
    onInsetTouchMove,
    onInsetTouchEnd,
    onPanelTouchStart,
    onPanelTouchMove,
    onPanelTouchEnd,
  };
}
