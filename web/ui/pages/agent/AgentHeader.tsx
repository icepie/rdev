import { Participants, type Participant } from "../../components/agent/participants";
import { HistorySearch } from "../../components/agent/history-search";
import { SERVER_AGENT_ID } from "../../components/agent/protocol";
import type { ThreadSinkOps } from "../../components/agent/thread-sink";
import { agentConversationURL } from "../../lib/agent-route";
import type { WebNotificationPermission } from "../../lib/web-notifications";
import { cn } from "../../lib/utils";
import { Button } from "../../components/button";
import { COARSE_POINTER_HEADER_ICON_BUTTON_CLASS } from "../../components/coarse-pointer-sizing";
import { Tooltip, TooltipContent, TooltipTrigger } from "../../components/tooltip";
import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuTrigger,
} from "../../components/dropdown-menu";
import { Icon } from "../../components/icon";

interface AgentHeaderProps {
  device: string;
  thread: string;
  currentThreadTitle: string;
  status: string;
  reconnecting: boolean;
  ready: boolean;
  routeBlocked: boolean;
  singlePane: boolean;
  sidebarOpen: boolean;
  panelOpen: boolean;
  participants: Participant[];
  participantError: string;
  primaryOps: ThreadSinkOps;
  copiedId: string | null;
  notificationPermission: WebNotificationPermission;
  sendRaw: (payload: Record<string, unknown>) => boolean;
  onOpenSidebar: () => void;
  onRefreshParticipants: () => void;
  onUpdateParticipant: (
    mode: string,
    target: string,
    password?: string,
    cwd?: string,
  ) => void;
  onRefreshLatest: () => void;
  onCopyLink: (url: string) => void;
  onEnableNotifications: () => void;
  onOpenRename: () => void;
  onRequestDelete: () => void;
  onManualReconnect: () => void;
  onTogglePanel: () => void;
  t: (k: string, v?: Record<string, string | number>) => string;
}

export function AgentHeader({
  device,
  thread,
  currentThreadTitle,
  status,
  reconnecting,
  ready,
  routeBlocked,
  singlePane,
  sidebarOpen,
  panelOpen,
  participants,
  participantError,
  primaryOps,
  copiedId,
  notificationPermission,
  sendRaw,
  onOpenSidebar,
  onRefreshParticipants,
  onUpdateParticipant,
  onRefreshLatest,
  onCopyLink,
  onEnableNotifications,
  onOpenRename,
  onRequestDelete,
  onManualReconnect,
  onTogglePanel,
  t,
}: AgentHeaderProps) {
  return (
    <div className="flex h-12 shrink-0 items-center gap-x-2 border-b border-border-seam px-3 text-xs text-muted-foreground select-none">
      <Button
        variant="ghost"
        size="icon"
        aria-label={t("rail.expand")}
        aria-expanded={sidebarOpen}
        onClick={onOpenSidebar}
        className={cn(COARSE_POINTER_HEADER_ICON_BUTTON_CLASS, "shrink-0 md:hidden")}
      >
        <Icon name="PanelLeft" />
      </Button>
      <span
        className={cn(
          "size-2 shrink-0 rounded-full",
          status === "connected"
            ? "bg-success"
            : status === "disconnected"
              ? "bg-destructive"
              : "bg-attention",
        )}
      />
      {reconnecting && <span className="shrink-0">{t("agent.reconnecting")}</span>}
      <span className="min-w-0 flex-1 truncate text-sm text-foreground">
        {currentThreadTitle}
      </span>
      {!routeBlocked && thread && device !== SERVER_AGENT_ID && (
        <Participants
          key={JSON.stringify([device, thread])}
          primary={device}
          rows={participants}
          error={participantError}
          ready={ready}
          t={t}
          onRefresh={onRefreshParticipants}
          onUpdate={onUpdateParticipant}
        />
      )}
      {!routeBlocked && thread && singlePane && (
        <HistorySearch
          device={device}
          thread={thread}
          ready={ready}
          ops={primaryOps}
          sendRaw={sendRaw}
          t={t}
          triggerVariant="icon"
          align="end"
        />
      )}
      {thread && (
        <DropdownMenu>
          <DropdownMenuTrigger asChild>
            <Button
              variant="ghost"
              size="icon"
              aria-label={t("agent.threadActions")}
              className={cn(COARSE_POINTER_HEADER_ICON_BUTTON_CLASS, "shrink-0")}
            >
              <Icon name="MoreHorizontal" />
            </Button>
          </DropdownMenuTrigger>
          <DropdownMenuContent align="start">
            <DropdownMenuItem disabled={!ready} onSelect={onRefreshLatest}>
              <Icon name="Refresh" className="size-4 shrink-0" />
              {t("agent.refreshLatest")}
            </DropdownMenuItem>
            <DropdownMenuItem
              disabled={!ready}
              onSelect={() =>
                onCopyLink(new URL(agentConversationURL(device, thread), window.location.origin).href)
              }
            >
              <Icon name="Copy" className="size-4 shrink-0" />
              {t(copiedId === "conversation-link" ? "common.copied" : "agent.copyLink")}
            </DropdownMenuItem>
            <DropdownMenuItem
              disabled={
                notificationPermission === "granted" ||
                notificationPermission === "denied" ||
                notificationPermission === "unsupported"
              }
              onSelect={onEnableNotifications}
            >
              {t(
                notificationPermission === "granted"
                  ? "agent.notificationsEnabled"
                  : notificationPermission === "denied"
                    ? "agent.notificationsBlocked"
                    : "agent.enableNotifications",
              )}
            </DropdownMenuItem>
            <DropdownMenuItem disabled={!ready} onSelect={onOpenRename}>
              <Icon name="Edit" className="size-4 shrink-0" />
              {t("agent.rename")}
            </DropdownMenuItem>
            <DropdownMenuItem disabled={!ready} variant="destructive" onSelect={onRequestDelete}>
              <Icon name="Trash2" className="size-4 shrink-0" />
              {t("agent.deleteThread")}
            </DropdownMenuItem>
          </DropdownMenuContent>
        </DropdownMenu>
      )}
      <div className="ml-auto flex min-w-0 items-center gap-2">
        {status === "disconnected" && device && (
          <Button variant="outline" size="sm" onClick={onManualReconnect}>
            {t("agent.reconnect")}
          </Button>
        )}
        <Tooltip>
          <TooltipTrigger asChild>
            <Button
              variant="ghost"
              size="icon"
              aria-label={t("agent.togglePanel")}
              aria-pressed={panelOpen}
              className={cn(COARSE_POINTER_HEADER_ICON_BUTTON_CLASS, "shrink-0")}
              onClick={onTogglePanel}
            >
              <Icon name="PanelRight" />
            </Button>
          </TooltipTrigger>
          <TooltipContent>{t("agent.togglePanel")}</TooltipContent>
        </Tooltip>
      </div>
    </div>
  );
}
