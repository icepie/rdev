import { PanelLeft } from "lucide-react";
import { createContext, useContext } from "react";
import { useI18n } from "./i18n";
import { cn } from "./utils";

export interface ShellDevicePicker {
  onDevicePick: (deviceId: string) => void;
  selectedDevice?: string;
}

export interface ShellSidebarCtx {
  isUnified: boolean;
  sidebarOpen: boolean;
  overlayMode: boolean;
  openSidebar: () => void;
  toggleSidebar: () => void;
  registerDevicePicker: (picker: ShellDevicePicker | null) => void;
}

export const ShellSidebarContext = createContext<ShellSidebarCtx>({
  isUnified: false,
  sidebarOpen: true,
  overlayMode: false,
  openSidebar: () => {},
  toggleSidebar: () => {},
  registerDevicePicker: () => {},
});

export function useShellSidebar(): ShellSidebarCtx {
  return useContext(ShellSidebarContext);
}

/**
 * In-flow sidebar trigger placed at the start of page headers & toolbars.
 * Automatically renders whenever the unified Veynode sidebar is collapsed on
 * desktop OR in overlay drawer mode on tablet/mobile (< 1024px) — never
 * floats over titles or tabs.
 */
export function ShellSidebarTrigger({
  className,
  onFallbackClick,
}: {
  className?: string;
  onFallbackClick?: () => void;
}) {
  const shell = useShellSidebar();
  const { t } = useI18n();

  if (shell.isUnified) {
    // Hidden when the desktop docked sidebar is already expanded.
    if (!shell.overlayMode && shell.sidebarOpen) return null;
    return (
      <button
        type="button"
        aria-label={t("rail.expand")}
        aria-expanded={shell.overlayMode ? shell.sidebarOpen : false}
        onClick={shell.openSidebar}
        className={cn(
          "inline-flex size-8 shrink-0 cursor-pointer items-center justify-center rounded-[10px] text-muted-foreground transition-colors hover:bg-sidebar-hover hover:text-foreground focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring/40 pointer-coarse:size-9",
          className,
        )}
      >
        <PanelLeft className="size-4" />
      </button>
    );
  }

  if (!onFallbackClick) return null;
  return (
    <button
      type="button"
      aria-label={t("nav.label")}
      onClick={onFallbackClick}
      className={cn(
        "inline-flex size-8 shrink-0 cursor-pointer items-center justify-center rounded-[10px] text-muted-foreground transition-colors hover:bg-sidebar-hover hover:text-foreground md:hidden pointer-coarse:size-9",
        className,
      )}
    >
      <PanelLeft className="size-4" />
    </button>
  );
}
