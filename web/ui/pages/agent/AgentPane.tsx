import type { MutableRefObject } from "react";
import type { Participant } from "../../components/agent/participants";
import { ChatPaneView } from "../../components/agent/chat-pane";
import { SecondaryChatPane } from "../../components/agent/split-panes";
import type { ThreadSink, ThreadSinkOps } from "../../components/agent/thread-sink";
import {
  SERVER_AGENT_ID,
  type ModelInfo,
  type PermMode,
  type ReasoningLevel,
} from "../../components/agent/protocol";
import type { ThreadInfo } from "../../components/agent/types";
import type { DeviceInfo } from "../../lib/api";
import type { PaneNode } from "../../lib/split-layout";
import { cn } from "../../lib/utils";
import { Icon } from "../../components/icon";

interface AgentPaneProps {
  pane: PaneNode;
  thread: string;
  currentThreadTitle: string;
  focusedPane: boolean;
  multi: boolean;
  threads: ThreadInfo[];
  modelFor: (tid: string) => string;
  selectThreadModel: (tid: string, id: string) => void;
  device: string;
  currentDevice:
    | (Pick<DeviceInfo, "id" | "os" | "osName" | "osId" | "metrics"> & { hostname?: string })
    | undefined;
  connectedDevices: DeviceInfo[];
  participantsByThread: Record<string, Participant[]>;
  ready: boolean;
  reconnecting: boolean;
  status: "disconnected" | "connecting" | "authing" | "connected";
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
  models: ModelInfo[];
  reasoning: ReasoningLevel;
  onReasoningChange: (level: ReasoningLevel) => void;
  permMode: PermMode;
  onPermModeChange: (mode: PermMode) => void;
  cwd: string;
  knownCwds: string[];
  branch: string;
  onSelectCwd: (path: string) => void;
  onCreateProject: () => void;
  onOpenFile: (path: string, lineStart?: number, lineEnd?: number) => void;
  sendRaw: (payload: Record<string, unknown>) => boolean;
  primary: ThreadSink;
  registerSecondary: (tid: string, ops: ThreadSinkOps) => () => void;
  registerPrimaryRefreshLatest: (fn: (() => void) | null) => void;
  addToChatFnsRef: MutableRefObject<Map<string, (text: string) => void>>;
  onFocusPane: (paneId: string) => void;
  onClosePane: (paneId: string) => void;
  t: (k: string, v?: Record<string, string | number>) => string;
}

export function AgentPane({
  pane,
  thread,
  currentThreadTitle,
  focusedPane,
  multi,
  threads,
  modelFor,
  selectThreadModel,
  device,
  currentDevice,
  connectedDevices,
  participantsByThread,
  ready,
  reconnecting,
  status,
  copiedId,
  onCopy,
  models,
  reasoning,
  onReasoningChange,
  permMode,
  onPermModeChange,
  cwd,
  knownCwds,
  branch,
  onSelectCwd,
  onCreateProject,
  onOpenFile,
  sendRaw,
  primary,
  registerSecondary,
  registerPrimaryRefreshLatest,
  addToChatFnsRef,
  onFocusPane,
  onClosePane,
  t,
}: AgentPaneProps) {
  const resolvedTid = pane.threadId ?? thread;
  const isCurrent = resolvedTid === thread;
  const info = threads.find((th) => th.id === resolvedTid);
  const paneModel = modelFor(resolvedTid);
  const title = isCurrent ? currentThreadTitle : info?.title || resolvedTid;

  const registerAddToChat = (fn: ((text: string) => void) | null) => {
    if (fn) addToChatFnsRef.current.set(pane.paneId, fn);
    else addToChatFnsRef.current.delete(pane.paneId);
  };

  const shared = {
    t,
    sendRaw,
    ready,
    offline:
      device !== SERVER_AGENT_ID &&
      !connectedDevices.some((item) => item.id === device) &&
      !(participantsByThread[JSON.stringify([device, resolvedTid])] ?? []).some(
        (p) => p.authorized && connectedDevices.some((d) => d.id === p.device),
      ),
    emptyHint: !device
      ? t("agent.selectDevice")
      : !ready
        ? reconnecting
          ? t("agent.reconnecting")
          : t(`agent.status.${status}`)
        : device === SERVER_AGENT_ID
          ? t("agent.serverEmpty")
          : t("agent.empty"),
    copiedId,
    onCopy,
    model: paneModel,
    models,
    onModelChange: (id: string) => selectThreadModel(resolvedTid, id),
    reasoning,
    onReasoningChange,
    permMode,
    onPermModeChange,
    device,
    deviceOs: currentDevice?.os,
    deviceOsName: currentDevice?.osName || currentDevice?.metrics?.osName,
    deviceOsId: currentDevice?.osId || currentDevice?.metrics?.osId,
    connStatus: status,
    contextWindow: models.find((item) => item.id === paneModel)?.contextWindow,
    onOpenFile,
    showInlineSearch: multi,
  };

  return (
    <div
      className="flex h-full min-h-0 flex-col bg-background"
      onPointerDown={() => {
        if (!focusedPane) onFocusPane(pane.paneId);
      }}
      onFocus={() => {
        if (!focusedPane) onFocusPane(pane.paneId);
      }}
    >
      {multi && (
        <div
          className={cn(
            "flex h-8 shrink-0 items-center gap-1.5 border-b border-border-seam px-2 text-xs select-none",
            focusedPane ? "bg-accent/40" : "bg-transparent",
          )}
        >
          {info?.running && (
            <Icon name="Spinner" className="size-3 shrink-0 animate-spin text-muted-foreground" />
          )}
          <span
            className={cn(
              "min-w-0 flex-1 truncate",
              focusedPane ? "text-foreground" : "text-muted-foreground",
            )}
            title={title}
          >
            {title}
          </span>
          <button
            type="button"
            aria-label={t("agent.closePane")}
            className="flex h-5 w-5 shrink-0 cursor-pointer items-center justify-center rounded-sm text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground max-md:pointer-coarse:h-9 max-md:pointer-coarse:w-9"
            onClick={() => onClosePane(pane.paneId)}
          >
            <Icon name="X" className="size-3.5" />
          </button>
        </div>
      )}
      {isCurrent ? (
        <ChatPaneView
          key={device}
          sink={primary}
          threadId={thread}
          {...shared}
          cwd={cwd}
          knownCwds={knownCwds}
          onSelectCwd={onSelectCwd}
          onCreateProject={onCreateProject}
          branch={branch}
          onRegisterAddToChat={registerAddToChat}
          onRegisterRefreshLatest={registerPrimaryRefreshLatest}
        />
      ) : (
        <SecondaryChatPane
          key={device + ":" + resolvedTid}
          threadId={resolvedTid}
          register={registerSecondary}
          onRegisterAddToChat={registerAddToChat}
          {...shared}
        />
      )}
    </div>
  );
}
