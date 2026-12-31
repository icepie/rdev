import type { Dispatch, MutableRefObject, SetStateAction } from "react";
import { parseParticipants, type Participant } from "../../components/agent/participants";
import { parseAutomation, type AutomationView } from "../../components/agent/automation";
import { clearQueueReturns } from "../../components/agent/queue-actions";
import {
  discardComposerTextDraft,
  reconcileComposerTextDrafts,
} from "../../components/agent/use-composer-text-draft";
import { takePendingResponse } from "../../components/agent/pending-response";
import {
  applyScopedMessage,
  isLiveReplay,
  setLiveReplay,
  type ThreadSinkOps,
} from "../../components/agent/thread-sink";
import {
  asString,
  parseAllThreads,
  parseModelCatalog,
  parsePermMode,
  parseReasoningLevel,
  parseStringArray,
  parseThreads,
  parseTodos,
  parseUsage,
  parseWorking,
  THREAD_SCOPED_OPS,
  TRANSCRIPT_OPS,
  type AllThreadsDevice,
  type ModelInfo,
  type PermMode,
  type ReasoningLevel,
} from "../../components/agent/protocol";
import type { ThreadInfo } from "../../components/agent/types";
import { forgetDevicePassword, rememberDevicePassword } from "../../lib/api";
import { showWebNotification } from "../../lib/web-notifications";
import { MODEL_KEY, REASONING_KEY, type DeleteTarget } from "./constants";

export interface AgentMessageContext {
  primaryOps: ThreadSinkOps;
  secondarySinksRef: MutableRefObject<Map<string, ThreadSinkOps>>;
  threadRef: MutableRefObject<string>;
  routeRef: MutableRefObject<{ device: string; thread: string }>;
  locationKeyRef: MutableRefObject<string>;
  pendingRouteSwitch: MutableRefObject<string>;
  pendingNewThread: MutableRefObject<string | null>;
  pendingPasswordRef: MutableRefObject<{ device: string; password: string } | null>;
  pendingDeleteRef: MutableRefObject<{ id: string; device: string; requestID: string } | null>;
  pendingRenameRef: MutableRefObject<Map<string, { id: string }>>;
  participantPasswordsRef: MutableRefObject<Map<string, { device: string; password: string }>>;
  dismissedAutomationPanelsRef: MutableRefObject<Set<string>>;
  automationRevealRef: MutableRefObject<
    (key: string, view: AutomationView | null, live: boolean) => boolean
  >;
  threadsLoadedRef: MutableRefObject<boolean>;
  handlePanelMessage: (msg: Record<string, unknown>) => boolean;
  resetPanelState: () => void;
  rejectPendingPanelRequests: (reason?: string) => void;
  navigateThread: (
    targetDevice: string,
    targetThread?: string,
    replace?: boolean,
    preserveTurn?: boolean,
  ) => void;
  noteAuthenticated: () => void;
  resetThreadModels: () => void;
  setRouteError: Dispatch<SetStateAction<string>>;
  setParticipantsByThread: Dispatch<SetStateAction<Record<string, Participant[]>>>;
  setParticipantErrors: Dispatch<SetStateAction<Record<string, string>>>;
  setAutomationViews: Dispatch<SetStateAction<Record<string, AutomationView>>>;
  setDesktopCastSeq: Dispatch<SetStateAction<number>>;
  setPanelOpen: Dispatch<SetStateAction<boolean>>;
  setModel: Dispatch<SetStateAction<string>>;
  setModels: Dispatch<SetStateAction<ModelInfo[]>>;
  setPermMode: Dispatch<SetStateAction<PermMode>>;
  setReasoning: Dispatch<SetStateAction<ReasoningLevel>>;
  setCwd: Dispatch<SetStateAction<string>>;
  setBranch: Dispatch<SetStateAction<string>>;
  setKnownCwds: Dispatch<SetStateAction<string[]>>;
  setThread: Dispatch<SetStateAction<string>>;
  setThreads: Dispatch<SetStateAction<ThreadInfo[]>>;
  setAllThreads: Dispatch<SetStateAction<AllThreadsDevice[] | null>>;
  setAuthed: (authed: boolean) => void;
  setStatus: (status: "disconnected" | "connecting" | "authing" | "connected") => void;
  setAuthError: (err: string) => void;
  setDeleteBusy: Dispatch<SetStateAction<boolean>>;
  setDeleteTarget: Dispatch<SetStateAction<DeleteTarget | null>>;
  setManagementError: Dispatch<SetStateAction<string>>;
  t: (k: string, v?: Record<string, string | number>) => string;
}

export function dispatchAgentMessage(
  msg: Record<string, unknown>,
  sourceDevice: string,
  ctx: AgentMessageContext,
): void {
  const { primaryOps, t } = ctx;
  const op = String(msg.op);
  const frameThread = asString(msg.thread);

  if (msg.type === "response" && msg.command === "get_subagent_messages") {
    const id = asString(msg.id);
    const owner = [primaryOps, ...ctx.secondarySinksRef.current.values()].find((ops) =>
      ops.workspaceReplies.current.has(id),
    );
    owner?.workspaceReplies.current.get(id)?.(msg);
    return;
  }
  if (op === "search_history") {
    const id = asString(msg.id);
    const owner = [primaryOps, ...ctx.secondarySinksRef.current.values()].find((ops) =>
      ops.workspaceReplies.current.has(id),
    );
    if (owner) applyScopedMessage(owner, msg, t);
    return;
  }
  if (op === "thread_switched") {
    const id = asString(msg.id);
    const owner = [primaryOps, ...ctx.secondarySinksRef.current.values()].find((ops) =>
      ops.workspaceReplies.current.has(id),
    );
    if (owner && id.startsWith("fork-")) {
      owner.workspaceReplies.current.get(id)?.(msg);
      ctx.navigateThread(sourceDevice, frameThread);
    }
  }
  if (
    op === "error" &&
    frameThread &&
    frameThread === ctx.routeRef.current.thread &&
    ctx.pendingRouteSwitch.current === frameThread
  ) {
    ctx.setRouteError(asString(msg.message) || t("common.error"));
    return;
  }
  if (
    !isLiveReplay() &&
    document.visibilityState === "hidden" &&
    (op === "done" || op === "error" || op === "stopped")
  ) {
    const statusKey =
      op === "done"
        ? "agent.notificationDone"
        : op === "error"
          ? "agent.notificationError"
          : "agent.notificationStopped";
    showWebNotification(t("agent.notificationTitle"), {
      body: t(statusKey),
      tag: `rdev-agent-${sourceDevice}-${frameThread || "current"}`,
      onClick: () => window.focus(),
    });
  }
  if (["participants", "auth_ok", "thread_switched", "reset_ok"].includes(op)) {
    const key = JSON.stringify([sourceDevice, frameThread]);
    const pending = ctx.participantPasswordsRef.current.get(String(msg.id ?? ""));
    if (pending) {
      ctx.participantPasswordsRef.current.delete(String(msg.id));
      if (
        !msg.error &&
        parseParticipants(msg.participants).some(
          (p) => p.device === pending.device && p.authorized,
        )
      ) {
        rememberDevicePassword(pending.device, pending.password);
      }
    }
    ctx.setParticipantsByThread((current) => ({
      ...current,
      [key]: parseParticipants(msg.participants),
    }));
    ctx.setParticipantErrors((current) => ({
      ...current,
      [key]: typeof msg.error === "string" ? msg.error : "",
    }));
    if (op === "participants") return;
  }

  if (op === "automation" || op === "auth_ok" || op === "thread_switched" || op === "reset_ok") {
    const view = parseAutomation(msg.automation);
    const key = JSON.stringify([sourceDevice, frameThread]);
    ctx.setAutomationViews((current) => {
      const next = { ...current };
      if (view) next[key] = view;
      else delete next[key];
      return next;
    });
    const reveal = ctx.automationRevealRef.current(key, view, op === "automation");
    if (op === "automation" && view?.kind === "desktop" && frameThread === ctx.threadRef.current) {
      ctx.setDesktopCastSeq((s) => s + 1);
    }
    if (
      reveal &&
      !ctx.dismissedAutomationPanelsRef.current.has(key) &&
      frameThread === ctx.threadRef.current
    ) {
      ctx.setPanelOpen(true);
    }
    if (op === "automation") return;
  }
  if (
    frameThread !== "" &&
    ctx.threadRef.current !== "" &&
    frameThread !== ctx.threadRef.current &&
    THREAD_SCOPED_OPS[op] === true
  ) {
    if (TRANSCRIPT_OPS[op] === true) {
      const ops = ctx.secondarySinksRef.current.get(frameThread);
      if (ops) applyScopedMessage(ops, msg, t);
    }
    return;
  }
  if (TRANSCRIPT_OPS[op] === true && op !== "thread_peeked") {
    applyScopedMessage(primaryOps, msg, t);
    if (op === "done") {
      const m = asString(msg.model);
      if (m) ctx.setModel(m);
    }
    return;
  }
  if (ctx.handlePanelMessage(msg)) return;

  switch (msg.op) {
    case "thread_deleted":
      if (frameThread && asString(msg.device)) {
        discardComposerTextDraft(JSON.stringify([asString(msg.device), frameThread]));
      }
      if (
        !ctx.pendingDeleteRef.current ||
        (asString(msg.id) && ctx.pendingDeleteRef.current.requestID !== asString(msg.id)) ||
        ctx.pendingDeleteRef.current.id !== frameThread ||
        ctx.pendingDeleteRef.current.device !== asString(msg.device)
      ) {
        break;
      }
      ctx.pendingDeleteRef.current = null;
      ctx.setDeleteBusy(false);
      ctx.setDeleteTarget((target) =>
        target?.id === frameThread && target.device === asString(msg.device) ? null : target,
      );
      ctx.setManagementError("");
      break;
    case "thread_pinned":
    case "thread_renamed":
      takePendingResponse(
        ctx.pendingRenameRef.current,
        asString(msg.id),
        JSON.stringify([asString(msg.device), frameThread]),
      );
      break;
    case "thread_action_error":
      if (
        ctx.pendingDeleteRef.current &&
        (!asString(msg.id) || ctx.pendingDeleteRef.current.requestID === asString(msg.id)) &&
        ctx.pendingDeleteRef.current.id === frameThread &&
        ctx.pendingDeleteRef.current.device === asString(msg.device)
      ) {
        ctx.pendingDeleteRef.current = null;
        ctx.setDeleteBusy(false);
        ctx.setManagementError(asString(msg.message) || t("common.error"));
        break;
      }
      if (
        takePendingResponse(
          ctx.pendingRenameRef.current,
          asString(msg.id),
          JSON.stringify([asString(msg.device), frameThread]),
        )
      ) {
        ctx.setManagementError(asString(msg.message) || t("common.error"));
      }
      break;
    case "auth":
      ctx.setStatus("authing");
      ctx.setAuthError("");
      break;
    case "auth_ok": {
      if (ctx.pendingPasswordRef.current) {
        rememberDevicePassword(
          ctx.pendingPasswordRef.current.device,
          ctx.pendingPasswordRef.current.password,
        );
        ctx.pendingPasswordRef.current = null;
      }
      ctx.setAuthed(true);
      ctx.setStatus("connected");
      primaryOps.resetTransient();
      ctx.setAuthError("");
      ctx.resetPanelState();
      primaryOps.setRunning(!!msg.running);
      ctx.setModels(parseModelCatalog(msg.models));
      primaryOps.setTurnUsage(parseUsage(msg.usage));
      const m = asString(msg.model);
      ctx.setModel(m);
      ctx.resetThreadModels();
      if (m) localStorage.setItem(MODEL_KEY, m);
      ctx.setPermMode(parsePermMode(msg.permissionMode));
      const authCwd = asString(msg.cwd);
      ctx.setCwd(authCwd);
      if (authCwd) {
        ctx.setKnownCwds((prev) => (prev.includes(authCwd) ? prev : [...prev, authCwd]));
      }
      ctx.setBranch(asString(msg.branch));
      const serverReasoning = parseReasoningLevel(msg.reasoningLevel);
      if (serverReasoning) {
        ctx.setReasoning(serverReasoning);
        localStorage.setItem(REASONING_KEY, serverReasoning);
      }
      const authThread = asString(msg.thread);
      ctx.setThread(authThread);
      ctx.threadRef.current = authThread;
      reconcileComposerTextDrafts(sourceDevice, authThread, msg.threads);
      ctx.setThreads(parseThreads(msg.threads));
      ctx.pendingRouteSwitch.current = "";
      primaryOps.setQueue(parseStringArray(msg.queue));
      primaryOps.setQueueIds(parseStringArray(msg.queueIds));
      primaryOps.setQueueModes(parseStringArray(msg.queueModes));
      primaryOps.setQueueError("");
      clearQueueReturns(primaryOps.queueReturns.current);
      primaryOps.setTodos(parseTodos(msg.todos));
      applyScopedMessage(primaryOps, { ...msg, op: "autonomy" }, t);
      primaryOps.openToolIds.current.clear();
      const working = parseWorking(msg.working, !!msg.running);
      primaryOps.setWorkingSince(working.since);
      primaryOps.setCurrentTool(working.tool);
      for (const ops of ctx.secondarySinksRef.current.values()) {
        ops.reset();
      }
      ctx.threadsLoadedRef.current = true;
      primaryOps.turnOpen.current = false;
      primaryOps.restoreHistory(msg, "snapshot");
      primaryOps.setHistoryError(asString(msg.historyError));
      primaryOps.scrollDown(true);
      if (Array.isArray(msg.live)) {
        setLiveReplay(true);
        try {
          for (const raw of msg.live) {
            if (raw && typeof raw === "object") {
              dispatchAgentMessage(raw as Record<string, unknown>, sourceDevice, ctx);
            }
          }
        } finally {
          setLiveReplay(false);
        }
      }
      ctx.noteAuthenticated();
      break;
    }
    case "auth_fail":
      ctx.pendingPasswordRef.current = null;
      forgetDevicePassword(sourceDevice);
      ctx.setAuthError(asString(msg.message) || t("common.passwordWrong"));
      break;
    case "thread_peeked":
      applyScopedMessage(primaryOps, msg, t);
      break;
    case "thread_list":
      ctx.threadsLoadedRef.current = true;
      ctx.setThreads(parseThreads(msg.threads));
      break;
    case "all_threads":
      ctx.setAllThreads(parseAllThreads(msg.devices));
      break;
    case "thread_meta": {
      const metaCwd = asString(msg.cwd);
      ctx.setCwd(metaCwd);
      if (metaCwd) {
        ctx.setKnownCwds((prev) => (prev.includes(metaCwd) ? prev : [...prev, metaCwd]));
      }
      ctx.setBranch(asString(msg.branch));
      break;
    }
    case "permission_mode":
      ctx.setPermMode(parsePermMode(msg.mode));
      break;
    case "reasoning_level": {
      const level = parseReasoningLevel(msg.level);
      if (level) {
        ctx.setReasoning(level);
        localStorage.setItem(REASONING_KEY, level);
      }
      break;
    }
    case "thread_switched": {
      ctx.rejectPendingPanelRequests("thread changed");
      primaryOps.resetTransient();
      const switchThread = asString(msg.thread);
      ctx.setThread(switchThread);
      ctx.threadRef.current = switchThread;
      ctx.pendingRouteSwitch.current = "";
      if (
        ctx.pendingNewThread.current === ctx.locationKeyRef.current &&
        ctx.routeRef.current.device === sourceDevice
      ) {
        ctx.pendingNewThread.current = null;
        ctx.navigateThread(sourceDevice, switchThread);
      }
      primaryOps.setTodos(parseTodos(msg.todos));
      applyScopedMessage(primaryOps, { ...msg, op: "autonomy" }, t);
      primaryOps.setQueue(parseStringArray(msg.queue));
      primaryOps.setQueueIds(parseStringArray(msg.queueIds));
      primaryOps.setQueueModes(parseStringArray(msg.queueModes));
      primaryOps.setQueueError("");
      clearQueueReturns(primaryOps.queueReturns.current);
      primaryOps.setRunning(!!msg.running);
      const switchWorking = parseWorking(msg.working, !!msg.running);
      primaryOps.setWorkingSince(switchWorking.since);
      primaryOps.setCurrentTool(switchWorking.tool);
      primaryOps.setTurnUsage(parseUsage(msg.usage));
      ctx.resetPanelState();
      primaryOps.restoreHistory(msg, "snapshot");
      primaryOps.setHistoryError(asString(msg.historyError));
      primaryOps.scrollDown(true);
      const switchCwd = asString(msg.cwd);
      ctx.setCwd(switchCwd);
      ctx.setBranch(asString(msg.branch));
      if (switchCwd) {
        ctx.setKnownCwds((previous) =>
          previous.includes(switchCwd) ? previous : [...previous, switchCwd],
        );
      }
      const switchModel = asString(msg.model);
      if (switchModel) {
        ctx.setModel(switchModel);
        localStorage.setItem(MODEL_KEY, switchModel);
      }
      if (Array.isArray(msg.live)) {
        setLiveReplay(true);
        try {
          for (const raw of msg.live) {
            if (raw && typeof raw === "object") {
              dispatchAgentMessage(raw as Record<string, unknown>, sourceDevice, ctx);
            }
          }
        } finally {
          setLiveReplay(false);
        }
      }
      break;
    }
  }
}
