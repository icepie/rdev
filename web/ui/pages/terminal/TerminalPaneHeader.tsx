import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuLabel,
  DropdownMenuSeparator,
  DropdownMenuTrigger,
} from "../../components/dropdown-menu";
import { Icon } from "../../components/icon";
import { MobileSidebarTrigger } from "../../components/split-layout";
import { COARSE_POINTER_HEADER_ICON_BUTTON_CLASS } from "../../components/coarse-pointer-sizing";
import { cn } from "../../lib/utils";
import type { ActiveTerminalEngine, TerminalRendererMode } from "../../lib/xterm-terminal";
import {
  MAX_TERMINAL_PANES,
  RENDERER_OPTIONS,
  engineBadgeKey,
  type TabMeta,
} from "./helpers";

interface TerminalPaneHeaderProps {
  paneId: string;
  focused: boolean;
  paneCount: number;
  paneMetas: TabMeta[];
  activeTabId: number | null;
  hasDevices: boolean;
  showKeyboardBar: boolean;
  rendererMode: TerminalRendererMode;
  activeEngine: ActiveTerminalEngine;
  onActivateTab: (tabId: number) => void;
  onCloseTab: (tabId: number) => void;
  onNewTab: () => void;
  onToggleKeyboardBar: () => void;
  onSelectRenderer: (mode: TerminalRendererMode) => void;
  onSplit: (direction: "right" | "bottom") => void;
  onClosePane: () => void;
  t: (k: string, v?: Record<string, string | number>) => string;
}

export function TerminalPaneHeader({
  focused,
  paneCount,
  paneMetas,
  activeTabId,
  hasDevices,
  showKeyboardBar,
  rendererMode,
  activeEngine,
  onActivateTab,
  onCloseTab,
  onNewTab,
  onToggleKeyboardBar,
  onSelectRenderer,
  onSplit,
  onClosePane,
  t,
}: TerminalPaneHeaderProps) {
  return (
    <div
      className={cn(
        "flex h-12 shrink-0 items-center gap-1 border-b bg-background px-2 text-xs select-none",
        focused ? "border-b-timeline-accent" : "border-b-border-seam",
      )}
    >
      <MobileSidebarTrigger/>
      <div className="scrollbar-none flex min-w-0 flex-1 items-center gap-1 overflow-x-auto">
        {paneMetas.map((m) => (
          <div
            key={m.id}
            className={cn(
              "flex h-8 min-w-0 max-w-56 shrink-0 items-center gap-1 rounded-md pr-1 max-md:pointer-coarse:h-9",
              m.id === activeTabId
                ? "bg-state-active text-foreground"
                : "text-muted-foreground hover:bg-state-hover",
            )}
          >
            <button
              type="button"
              aria-pressed={m.id === activeTabId}
              title={m.deviceId}
              onClick={() => onActivateTab(m.id)}
              className="flex h-full min-w-0 cursor-pointer items-center gap-1.5 rounded-sm px-1.5 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-inset focus-visible:ring-ring"
            >
              <span
                className={cn(
                  "size-1.5 shrink-0 rounded-full",
                  m.status === "connected"
                    ? "bg-success"
                    : m.status === "authing"
                      ? "bg-attention"
                      : "bg-destructive",
                )}
              />
              <span className="max-w-[160px] truncate">{m.deviceId}</span>
            </button>
            <button
              type="button"
              aria-label={`${t("common.close")}: ${m.deviceId}`}
              onClick={(e) => {
                e.stopPropagation();
                onCloseTab(m.id);
              }}
              className="cursor-pointer rounded-sm p-1 leading-none text-muted-foreground hover:bg-destructive/10 hover:text-destructive-text focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring max-md:pointer-coarse:flex max-md:pointer-coarse:size-9 max-md:pointer-coarse:shrink-0 max-md:pointer-coarse:items-center max-md:pointer-coarse:justify-center"
            >
              <Icon name="X" className="size-3" />
            </button>
          </div>
        ))}
        {/* New tab in THIS pane, on its active tab's device. */}
        <button
          type="button"
          aria-label={t("terminal.newTab")}
          disabled={!hasDevices}
          onClick={onNewTab}
          className={cn(
            COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
            "flex shrink-0 cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground disabled:opacity-40",
          )}
        >
          <Icon name="Plus" className="size-3.5" />
        </button>
      </div>
      {/* Renderer switcher + Pane split / close (agent-page style). */}
      <div className="flex shrink-0 items-center gap-0.5">
        {focused && (
          <>
            <button
              type="button"
              aria-pressed={showKeyboardBar}
              aria-label={t("terminal.keyboardBar")}
              title={t("terminal.keyboardBar")}
              onClick={onToggleKeyboardBar}
              className={cn(
                COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
                "mr-0.5 flex cursor-pointer items-center justify-center rounded-md border transition-colors",
                showKeyboardBar
                  ? "border-primary/50 bg-primary/10 text-primary"
                  : "border-transparent text-muted-foreground hover:bg-state-hover hover:text-foreground",
              )}
            >
              <Icon name="Keyboard" className="size-3.5" />
            </button>
            <DropdownMenu>
              <DropdownMenuTrigger asChild>
                <button
                  type="button"
                  aria-label={t("terminal.renderer")}
                  title={t("terminal.renderer")}
                  className="mr-0.5 flex h-7 shrink-0 cursor-pointer items-center gap-1 rounded-md border border-border-seam bg-card px-2 text-[11px] font-medium text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground pointer-coarse:h-8"
                >
                  <Icon name="SlidersHorizontal" className="size-3 shrink-0" />
                  <span>{t(engineBadgeKey(activeEngine))}</span>
                </button>
              </DropdownMenuTrigger>
              <DropdownMenuContent align="end" className="w-56">
                <DropdownMenuLabel className="text-xs">
                  {t("terminal.renderer")}
                </DropdownMenuLabel>
                <DropdownMenuSeparator />
                {RENDERER_OPTIONS.map((opt) => (
                  <DropdownMenuItem
                    key={opt.mode}
                    onSelect={() => onSelectRenderer(opt.mode)}
                    className="flex items-center justify-between gap-2 text-xs"
                  >
                    <span>{t(opt.key)}</span>
                    {rendererMode === opt.mode && (
                      <Icon name="Check" className="size-3.5 text-primary" />
                    )}
                  </DropdownMenuItem>
                ))}
              </DropdownMenuContent>
            </DropdownMenu>
          </>
        )}
        <button
          type="button"
          aria-label={t("split.right")}
          title={t("split.right")}
          disabled={paneCount >= MAX_TERMINAL_PANES}
          onClick={() => onSplit("right")}
          className={cn(
            COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
            "flex cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground disabled:opacity-40",
          )}
        >
          <Icon name="PanelRight" className="size-3.5" />
        </button>
        <button
          type="button"
          aria-label={t("split.down")}
          title={t("split.down")}
          disabled={paneCount >= MAX_TERMINAL_PANES}
          onClick={() => onSplit("bottom")}
          className={cn(
            COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
            "flex cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground disabled:opacity-40",
          )}
        >
          <Icon name="PanelBottom" className="size-3.5" />
        </button>
        {paneCount > 1 && (
          <button
            type="button"
            aria-label={t("split.close")}
            title={t("split.close")}
            onClick={onClosePane}
            className={cn(
              COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
              "flex cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground",
            )}
          >
            <Icon name="X" className="size-3.5" />
          </button>
        )}
      </div>
    </div>
  );
}
