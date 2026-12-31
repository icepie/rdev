import { type Participant } from "../components/agent/participants";
import { createAutomationRevealTracker, type AutomationView } from "../components/agent/automation";
import { DesktopCastFloat } from "../components/agent/desktop-cast-float";
import { useThreadModels } from "../components/agent/use-thread-models";
import { useAgentConnection, type AgentConnectionHandlers } from "../components/agent/use-agent-connection";
import { AgentConnectionError } from "../components/agent/connection-error";
import { shouldTogglePanel } from "../components/agent/panel-shortcut";
import { type RenameTarget } from "../components/agent/thread-rename-dialog";
import { ThreadSidebar } from "../components/agent/thread-sidebar";
import { SIDEBAR_MIN_WIDTH, SIDEBAR_MAX_WIDTH, SIDEBAR_DEFAULT_WIDTH } from "../components/workspace-sidebar";
import {
  Fragment,
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
  type CSSProperties,
} from "react";
import {
  Panel,
  PanelGroup,
  type ImperativePanelHandle,
} from "react-resizable-panels";
import { useLocation, useNavigate, useParams, useSearchParams } from "react-router-dom";
import { agentConversationURL, agentRouteState, readAgentRoute } from "../lib/agent-route";
import { setRailControl } from "../lib/rail-control";
import { useI18n } from "../lib/i18n";
import { useDevices } from "../lib/devices";
import {
  requestWebNotificationPermission,
  webNotificationPermission,
  type WebNotificationPermission,
} from "../lib/web-notifications";
import { cn } from "../lib/utils";
import { Button } from "../components/button";
import { useIsCompactViewport } from "../components/hooks/use-compact-viewport";
import { usePointerCoarse } from "../components/hooks/use-pointer-coarse";
import { useCopy } from "../lib/clipboard";
import { SERVER_AGENT_ID } from "../components/agent/protocol";
import { AgentRightPanel, type PanelDock } from "../components/agent/right-panel";
import { SplitContainer } from "../components/agent/split-panes";
import { useThreadSink, type ThreadSinkOps } from "../components/agent/thread-sink";
import {
  parseReasoningLevel,
  type AllThreadsDevice,
  type ModelInfo,
  type PermMode,
  type ReasoningLevel,
} from "../components/agent/protocol";
import {
  countPanes,
  listPanes,
  parseLayout,
  removePane,
  replacePaneThread,
  resizeSplit,
  serializeLayout,
  setFocus,
  singlePaneLayout,
  reconcileThreadPanes,
  type PaneNode,
  type SplitLayout,
} from "../lib/split-layout";
import type { ThreadInfo } from "../components/agent/types";
import {
  PANEL_DOCK_KEY,
  PANEL_FULL_KEY,
  PANEL_OPEN_KEY,
  PANEL_TRANSITION_CLASS,
  PANEL_WIDTH_KEY,
  REASONING_KEY,
  SIDEBAR_KEY,
  SIDEBAR_WIDTH_KEY,
  SPLIT_KEY_PREFIX,
  type DeleteTarget,
  type OpenFileSignal,
} from "./agent/constants";
import { useAgentPanelRequests } from "./agent/useAgentPanelRequests";
import { useSplitThreadDrag } from "./agent/useSplitThreadDrag";
import { useSwipeGestures } from "./agent/useSwipeGestures";
import { dispatchAgentMessage } from "./agent/dispatchAgentMessage";
import { AgentHeader } from "./agent/AgentHeader";
import { AgentDialogs } from "./agent/AgentDialogs";
import { AgentDragOverlays } from "./agent/AgentDragOverlays";
import { AgentPane } from "./agent/AgentPane";
import {
  AgentCompactPanelShelf,
  AgentPanelResizeHandle,
} from "./agent/AgentRightPanelChrome";

export function AgentPage() {
  const { t } = useI18n();
  const { devices: connectedDevices } = useDevices();
  const devices = useMemo(
    () => [
      { id: SERVER_AGENT_ID, displayName: undefined, hostname: t("agent.server"), hasPassword: false, connectedAt: "" },
      ...connectedDevices,
    ],
    [connectedDevices, t],
  );
  const [copiedId, copy] = useCopy();
  const [searchParams] = useSearchParams();
  const { threadId } = useParams();
  const location = useLocation();
  const navigate = useNavigate();
  const route = readAgentRoute(threadId, searchParams);
  const routeRef = useRef(route);
  routeRef.current = route;
  const locationRef = useRef(location);
  locationRef.current = location;
  const locationKeyRef = useRef(location.key);
  locationKeyRef.current = location.key;
  const pendingRouteSwitch = useRef("");
  const pendingNewThread = useRef<string | null>(null);
  const [routeError, setRouteError] = useState("");
  const navigateThread = useCallback(
    (targetDevice: string, targetThread = "", replace = false, preserveTurn = false) => {
      const params = new URLSearchParams(locationRef.current.search);
      if (!preserveTurn) params.delete("turn");
      if (!preserveTurn) params.delete("message");
      navigate(agentConversationURL(targetDevice, targetThread, params), { replace });
    },
    [navigate],
  );

  const [device, setDeviceState] = useState("");
  const [model, setModel] = useState("");
  const [models, setModels] = useState<ModelInfo[]>([]);
  const [notificationPermission, setNotificationPermission] =
    useState<WebNotificationPermission>(webNotificationPermission);
  const enableWebNotifications = useCallback(() => {
    void requestWebNotificationPermission()
      .then(setNotificationPermission)
      .catch(() => setNotificationPermission("denied"));
  }, []);
  const pendingPasswordRef = useRef<{ device: string; password: string } | null>(null);
  const [threads, setThreads] = useState<ThreadInfo[]>([]);
  const { modelFor, select: selectThreadModel, reset: resetThreadModels } = useThreadModels(threads, model);
  const [allThreads, setAllThreads] = useState<AllThreadsDevice[] | null>(null);
  const [thread, setThread] = useState("");
  const threadRef = useRef("");
  useEffect(() => {
    threadRef.current = thread;
  }, [thread]);
  const [permMode, setPermMode] = useState<PermMode>("write");
  const [reasoning, setReasoning] = useState<ReasoningLevel>(
    () => parseReasoningLevel(localStorage.getItem(REASONING_KEY)) ?? "medium",
  );
  const [cwd, setCwd] = useState("");
  const [branch, setBranch] = useState("");
  const [knownCwds, setKnownCwds] = useState<string[]>([]);
  const [createProjectOpen, setCreateProjectOpen] = useState(false);
  const [renameOpen, setRenameOpen] = useState(false);
  const [renameTarget, setRenameTarget] = useState<RenameTarget | null>(null);
  const [deleteTarget, setDeleteTarget] = useState<DeleteTarget | null>(null);
  const [deleteBusy, setDeleteBusy] = useState(false);
  const pendingDeleteRef = useRef<{ id: string; device: string; requestID: string } | null>(null);
  const pendingRenameRef = useRef(new Map<string, { id: string }>());
  const [managementError, setManagementError] = useState("");
  const [renamingId, setRenamingId] = useState<string | null>(null);

  const isNarrow = useIsCompactViewport();
  const isCoarse = usePointerCoarse();
  const [desktopSidebarOpen, setDesktopSidebarOpen] = useState(
    () => localStorage.getItem(SIDEBAR_KEY) !== "0",
  );
  const [mobileSidebarOpen, setMobileSidebarOpen] = useState(false);
  const sidebarOpen = isNarrow ? mobileSidebarOpen : desktopSidebarOpen;
  const setSidebarOpen = useCallback(
    (open: boolean) => {
      if (isNarrow) {
        setMobileSidebarOpen(open);
      } else {
        localStorage.setItem(SIDEBAR_KEY, open ? "1" : "0");
        setDesktopSidebarOpen(open);
      }
    },
    [isNarrow],
  );
  useEffect(() => {
    setRailControl({ collapsed: !sidebarOpen, toggle: () => setSidebarOpen(!sidebarOpen) });
    return () => setRailControl(null);
  }, [sidebarOpen, setSidebarOpen]);

  const [sidebarWidth, setSidebarWidth] = useState(() => {
    const saved = parseFloat(localStorage.getItem(SIDEBAR_WIDTH_KEY) ?? "");
    return Number.isFinite(saved)
      ? Math.min(SIDEBAR_MAX_WIDTH, Math.max(SIDEBAR_MIN_WIDTH, saved))
      : SIDEBAR_DEFAULT_WIDTH;
  });
  const [sidebarDragging, setSidebarDragging] = useState(false);
  const dismissedAutomationPanelsRef = useRef(new Set<string>());
  const automationRevealRef = useRef(createAutomationRevealTracker());
  const participantPasswordsRef = useRef(new Map<string, { device: string; password: string }>());
  const [participantsByThread, setParticipantsByThread] = useState<Record<string, Participant[]>>({});
  const [participantErrors, setParticipantErrors] = useState<Record<string, string>>({});
  const [automationViews, setAutomationViews] = useState<Record<string, AutomationView>>({});
  const [desktopCastSeq, setDesktopCastSeq] = useState(0);

  const [panelOpen, setPanelOpen] = useState(() => localStorage.getItem(PANEL_OPEN_KEY) === "1");
  const [panelTouched, setPanelTouched] = useState(
    () => localStorage.getItem(PANEL_OPEN_KEY) === "1",
  );
  useEffect(() => {
    if (panelOpen) setPanelTouched(true);
  }, [panelOpen]);
  const [initialPanelWidth] = useState(() => {
    const saved = parseFloat(localStorage.getItem(PANEL_WIDTH_KEY) ?? "");
    return Number.isFinite(saved) && saved >= 5 && saved <= 95 ? saved : 50;
  });
  const [panelDock, setPanelDock] = useState<PanelDock>(() => {
    const saved = localStorage.getItem(PANEL_DOCK_KEY);
    return saved === "left" || saved === "top" || saved === "bottom" ? saved : "right";
  });
  const [panelFull, setPanelFull] = useState(() => localStorage.getItem(PANEL_FULL_KEY) === "1");
  const setDock = useCallback((dock: PanelDock) => {
    setPanelDock(dock);
    localStorage.setItem(PANEL_DOCK_KEY, dock);
  }, []);
  const togglePanelFull = useCallback(() => {
    setPanelFull((prev) => {
      localStorage.setItem(PANEL_FULL_KEY, prev ? "0" : "1");
      return !prev;
    });
  }, []);

  const requestSeqRef = useRef(0);
  useEffect(() => {
    if (isNarrow && panelOpen) setMobileSidebarOpen(false);
  }, [isNarrow, panelOpen]);
  const [transitionsReady, setTransitionsReady] = useState(false);
  const [panelDragging, setPanelDragging] = useState(false);
  const [groupWidth, setGroupWidth] = useState(0);

  const connectionHandlers = useRef<AgentConnectionHandlers>({
    message: () => {},
    replace: () => {},
    closed: () => {},
  });
  const {
    wsRef,
    status,
    setStatus,
    authed,
    setAuthed,
    authError,
    setAuthError,
    reconnecting,
    setReconnecting,
    statusRef,
    connect,
    disconnect,
    noteAuthenticated,
  } = useAgentConnection({ t, handlers: connectionHandlers });

  const {
    fileStates,
    changes,
    diffs,
    requestChanges,
    requestDiff,
    requestFileRead,
    requestFileSearch,
    listDir,
    mkdirDir,
    resetPanelState,
    invalidateForCwdChange,
    clearFileRequests,
    rejectPendingPanelRequests,
    handlePanelMessage,
  } = useAgentPanelRequests({ wsRef, requestSeqRef, t });

  const rightPanelRef = useRef<ImperativePanelHandle>(null);
  const panelWidthRef = useRef(initialPanelWidth);
  const panelSizingRef = useRef<HTMLDivElement>(null);

  const primary = useThreadSink();
  const primaryOps = primary.ops;
  const secondarySinksRef = useRef(new Map<string, ThreadSinkOps>());

  const [layout, setLayoutState] = useState<SplitLayout>(() => singlePaneLayout());
  const layoutRef = useRef(layout);
  const threadsLoadedRef = useRef(false);

  const { drag, dropHover, suppressClickRef, onRowPointerDown } = useSplitThreadDrag({
    device,
    threadRef,
    layoutRef,
    setLayoutState,
    navigateThread,
  });

  const currentDevice = devices.find((d) => d.id === device);

  /* ── Right panel layout & transitions ── */

  useEffect(() => {
    let second = 0;
    const first = window.requestAnimationFrame(() => {
      second = window.requestAnimationFrame(() => setTransitionsReady(true));
    });
    const fallback = window.setTimeout(() => setTransitionsReady(true), 500);
    return () => {
      window.cancelAnimationFrame(first);
      window.cancelAnimationFrame(second);
      window.clearTimeout(fallback);
    };
  }, []);

  useEffect(() => {
    const el = panelSizingRef.current;
    if (!el) return;
    const ro = new ResizeObserver((entries) => {
      setGroupWidth(entries[0]?.contentRect.width ?? 0);
    });
    ro.observe(el);
    return () => ro.disconnect();
  }, []);

  useEffect(() => {
    const panel = rightPanelRef.current;
    if (!panel) return;
    if (panelOpen && !isNarrow) {
      const width = panelWidthRef.current;
      panel.expand();
      panel.resize(width);
    } else {
      panel.collapse();
    }
  }, [panelOpen, isNarrow, panelDock]);

  const togglePanel = useCallback(() => {
    setPanelOpen((prev) => {
      const next = !prev;
      if (!next) dismissedAutomationPanelsRef.current.add(JSON.stringify([device, threadRef.current]));
      localStorage.setItem(PANEL_OPEN_KEY, next ? "1" : "0");
      if (next && window.innerWidth < 768) setMobileSidebarOpen(false);
      return next;
    });
  }, [device]);

  const [openFileSignal, setOpenFileSignal] = useState<OpenFileSignal | null>(null);
  const openFileInPanel = useCallback((path: string, lineStart?: number, lineEnd?: number) => {
    setPanelOpen((prev) => {
      if (!prev) localStorage.setItem(PANEL_OPEN_KEY, "1");
      return true;
    });
    setOpenFileSignal({ path, nonce: Date.now(), lineStart, lineEnd });
  }, []);

  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if (!shouldTogglePanel(e)) return;
      e.preventDefault();
      togglePanel();
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [togglePanel]);

  useEffect(() => {
    if (panelOpen && authed && status === "connected" && changes === null) {
      requestChanges();
    }
  }, [panelOpen, authed, status, changes, requestChanges]);

  const addToChatFnsRef = useRef(new Map<string, (text: string) => void>());
  const insertIntoFocusedComposer = useCallback(
    (text: string) => {
      const fn =
        addToChatFnsRef.current.get(layout.focusedPaneId) ??
        addToChatFnsRef.current.values().next().value;
      fn?.(text);
    },
    [layout.focusedPaneId],
  );

  const settleConnectionPending = useCallback(
    (reason: string) => {
      rejectPendingPanelRequests(reason);
      for (const ops of [primaryOps, ...secondarySinksRef.current.values()]) {
        [...ops.workspaceReplies.current.values()].forEach((reply) => reply(null));
      }
      if (pendingDeleteRef.current || pendingRenameRef.current.size > 0) {
        setManagementError(t("common.disconnected"));
      }
      pendingDeleteRef.current = null;
      pendingRenameRef.current.clear();
      setDeleteBusy(false);
    },
    [primaryOps, rejectPendingPanelRequests, t],
  );

  const handleConnectionClosed = useCallback(
    (_event: CloseEvent, _deviceId: string, _rejected: boolean) => {
      settleConnectionPending("disconnected");
      if (primaryOps.turnOpen.current) primaryOps.finishTurn();
      primaryOps.resetTransient();
      primaryOps.setRunning(false);
      for (const ops of secondarySinksRef.current.values()) {
        if (ops.turnOpen.current) ops.finishTurn();
        ops.resetTransient();
        ops.setRunning(false);
      }
    },
    [primaryOps, settleConnectionPending],
  );

  const panelMinPct = groupWidth > 0 ? Math.min(45, (240 / groupWidth) * 100) : 20;
  const verticalDock = panelDock === "top" || panelDock === "bottom";
  const panelBefore = panelDock === "left" || panelDock === "top";

  /* ── Connection lifecycle & WS message router ── */

  const sendRaw = useCallback(
    (payload: Record<string, unknown>): boolean => {
      const ws = wsRef.current;
      if (!ws || ws.readyState !== WebSocket.OPEN || statusRef.current !== "connected") return false;
      ws.send(JSON.stringify(payload));
      return true;
    },
    [wsRef, statusRef],
  );

  const registerSecondary = useCallback((tid: string, ops: ThreadSinkOps) => {
    secondarySinksRef.current.set(tid, ops);
    return () => {
      if (secondarySinksRef.current.get(tid) === ops) {
        secondarySinksRef.current.delete(tid);
      }
    };
  }, []);

  const handleMessage = useCallback(
    (msg: Record<string, unknown>, sourceDevice: string) => {
      dispatchAgentMessage(msg, sourceDevice, {
        primaryOps,
        secondarySinksRef,
        threadRef,
        routeRef,
        locationKeyRef,
        pendingRouteSwitch,
        pendingNewThread,
        pendingPasswordRef,
        pendingDeleteRef,
        pendingRenameRef,
        participantPasswordsRef,
        dismissedAutomationPanelsRef,
        automationRevealRef,
        threadsLoadedRef,
        handlePanelMessage,
        resetPanelState,
        rejectPendingPanelRequests,
        navigateThread,
        noteAuthenticated,
        resetThreadModels,
        setRouteError,
        setParticipantsByThread,
        setParticipantErrors,
        setAutomationViews,
        setDesktopCastSeq,
        setPanelOpen,
        setModel,
        setModels,
        setPermMode,
        setReasoning,
        setCwd,
        setBranch,
        setKnownCwds,
        setThread,
        setThreads,
        setAllThreads,
        setAuthed,
        setStatus,
        setAuthError,
        setDeleteBusy,
        setDeleteTarget,
        setManagementError,
        t,
      });
    },
    [
      primaryOps,
      handlePanelMessage,
      resetPanelState,
      rejectPendingPanelRequests,
      navigateThread,
      noteAuthenticated,
      resetThreadModels,
      setAuthed,
      setAuthError,
      setStatus,
      t,
    ],
  );

  connectionHandlers.current = {
    message: handleMessage,
    replace: (reason) => {
      settleConnectionPending(reason);
      pendingPasswordRef.current = null;
    },
    closed: handleConnectionClosed,
  };

  const activateDevice = useCallback(
    (id: string) => {
      setDeviceState(id);
      rejectPendingPanelRequests("device changed");
      pendingDeleteRef.current = null;
      pendingRenameRef.current.clear();
      setDeleteBusy(false);
      setManagementError("");
      pendingRouteSwitch.current = "";
      pendingNewThread.current = null;
      primaryOps.reset();
      for (const ops of secondarySinksRef.current.values()) ops.reset();
      setModels([]);
      setModel("");
      resetThreadModels();
      setThreads([]);
      setThread("");
      threadRef.current = "";
      setAuthError("");
      setPermMode("write");
      setReasoning(parseReasoningLevel(localStorage.getItem(REASONING_KEY)) ?? "medium");
      threadsLoadedRef.current = false;
      setReconnecting(false);
      disconnect();
      setAuthed(false);
      setCwd("");
      setBranch("");
      setKnownCwds([]);
      resetPanelState();
      setStatus("disconnected");
      if (id) connect(id);
    },
    [
      connect,
      disconnect,
      primaryOps,
      rejectPendingPanelRequests,
      resetPanelState,
      resetThreadModels,
      setAuthed,
      setAuthError,
      setReconnecting,
      setStatus,
    ],
  );

  const setDevice = useCallback((id: string) => navigateThread(id), [navigateThread]);
  const routeState = agentRouteState(route, device, thread, authed, threads);
  const routeBlocked = routeState !== "selected" && routeState !== "default";

  useEffect(() => {
    setRouteError("");
    pendingRouteSwitch.current = "";
    pendingNewThread.current = null;
    if (route.device !== device) activateDevice(route.device);
  }, [route.device, route.thread, location.key, device, activateDevice]);

  useEffect(() => {
    if (routeState === "default" && thread) {
      navigateThread(device, thread, true, true);
    } else if (routeState === "selected" && (!threadId || searchParams.has("thread"))) {
      navigateThread(device, thread, true, true);
    } else if (
      routeState === "switch" &&
      !routeError &&
      pendingNewThread.current === null &&
      pendingRouteSwitch.current !== route.thread
    ) {
      pendingRouteSwitch.current = route.thread;
      wsRef.current?.send(JSON.stringify({ op: "switch_thread", thread: route.thread }));
    }
  }, [
    routeState,
    route.thread,
    routeError,
    device,
    thread,
    threadId,
    searchParams,
    navigateThread,
    wsRef,
  ]);

  useEffect(
    () => () => {
      clearFileRequests();
      rejectPendingPanelRequests();
      disconnect(false);
    },
    [disconnect, clearFileRequests, rejectPendingPanelRequests],
  );

  /* ── Actions ── */

  const ready =
    !routeBlocked &&
    !routeError &&
    authed &&
    status === "connected" &&
    wsRef.current?.readyState === WebSocket.OPEN;

  const newThread = () => {
    if (!authed || wsRef.current?.readyState !== WebSocket.OPEN) return;
    pendingNewThread.current = locationRef.current.key;
    wsRef.current.send(JSON.stringify({ op: "new_thread" }));
  };

  const manualReconnect = useCallback(() => {
    if (device) connect(device);
  }, [connect, device]);

  const sendSetCwd = (path: string) => {
    if (wsRef.current?.readyState === WebSocket.OPEN) {
      invalidateForCwdChange();
      wsRef.current.send(JSON.stringify({ op: "set_cwd", path }));
    }
  };

  const renameThread = (id: string, title: string, targetDevice = device): boolean => {
    if (!title || !id) return false;
    setManagementError("");
    const requestID = `rename_${++requestSeqRef.current}`;
    const sent = sendRaw({
      op: "rename_thread",
      id: requestID,
      thread: id,
      device: targetDevice,
      title,
    });
    if (sent) pendingRenameRef.current.set(JSON.stringify([targetDevice, id]), { id: requestID });
    else setManagementError(t("common.disconnected"));
    return sent;
  };

  const currentThreadTitle = routeBlocked
    ? route.thread || t("common.loading")
    : threads.find((th) => th.id === thread)?.title || t("agent.newThread");

  const openRenameDialog = () => {
    setRenameTarget({ id: thread, device, title: currentThreadTitle });
    setRenameOpen(true);
  };

  const confirmDeleteThread = () => {
    if (!deleteTarget || deleteBusy) return;
    setManagementError("");
    const requestID = `delete_${++requestSeqRef.current}`;
    if (
      sendRaw({
        op: "delete_thread",
        id: requestID,
        thread: deleteTarget.id,
        device: deleteTarget.device,
      })
    ) {
      pendingDeleteRef.current = { id: deleteTarget.id, device: deleteTarget.device, requestID };
      setDeleteBusy(true);
    }
  };

  const selectPermMode = useCallback(
    (mode: PermMode) => {
      setPermMode(mode);
      sendRaw({ op: "set_permission_mode", mode });
    },
    [sendRaw],
  );

  const selectReasoning = useCallback(
    (level: ReasoningLevel) => {
      setReasoning(level);
      localStorage.setItem(REASONING_KEY, level);
      sendRaw({ op: "set_reasoning_level", level });
    },
    [sendRaw],
  );

  const submitPassword = (pw: string): boolean => {
    const ws = wsRef.current;
    if (!pw || ws?.readyState !== WebSocket.OPEN) {
      setAuthError(t("common.disconnected"));
      return false;
    }
    setAuthError("");
    ws.send(JSON.stringify({ op: "auth", password: pw }));
    pendingPasswordRef.current = { device, password: pw };
    return true;
  };

  /* ── Split-screen layout persistence & reconciliation ── */

  useEffect(() => {
    const saved = device ? parseLayout(localStorage.getItem(SPLIT_KEY_PREFIX + device)) : null;
    setLayoutState(saved ?? singlePaneLayout());
  }, [device]);

  useEffect(() => {
    layoutRef.current = layout;
    if (device) {
      localStorage.setItem(SPLIT_KEY_PREFIX + device, serializeLayout(layout));
    }
  }, [layout, device]);

  useEffect(() => {
    if (!thread) return;
    const l = layoutRef.current;
    const visible = listPanes(l.root).some((p) => (p.threadId ?? thread) === thread);
    if (!visible) {
      setLayoutState(replacePaneThread(l, l.focusedPaneId, null));
    }
  }, [thread]);

  useEffect(() => {
    if (routeState !== "selected") return;
    setLayoutState((current) => {
      const pane = listPanes(current.root).find(
        (item) => item.threadId === null || item.threadId === route.thread,
      );
      return pane ? setFocus(current, pane.paneId) : current;
    });
  }, [routeState, route.thread]);

  useEffect(() => {
    if (!threadsLoadedRef.current) return;
    const ids = new Set(threads.map((th) => th.id));
    setLayoutState((l) => reconcileThreadPanes(l, thread, ids));
  }, [threads, thread]);

  const onSplitResize = useCallback(
    (path: readonly number[], childIndex: number, pairFraction: number) => {
      setLayoutState((l) => resizeSplit(l, path, childIndex, pairFraction));
    },
    [],
  );

  const openThreadIds = useMemo(() => {
    const ids = new Set<string>();
    for (const p of listPanes(layout.root)) {
      if (!isNarrow || p.paneId === layout.focusedPaneId) ids.add(p.threadId ?? thread);
    }
    return ids;
  }, [layout, thread, isNarrow]);

  const primaryRefreshLatestRef = useRef<(() => void) | null>(null);
  const registerPrimaryRefreshLatest = useCallback((fn: (() => void) | null) => {
    primaryRefreshLatestRef.current = fn;
  }, []);

  const renderPane = (pane: PaneNode) => (
    <AgentPane
      pane={pane}
      thread={thread}
      currentThreadTitle={currentThreadTitle}
      focusedPane={layout.focusedPaneId === pane.paneId}
      multi={countPanes(layout.root) > 1}
      threads={threads}
      modelFor={modelFor}
      selectThreadModel={selectThreadModel}
      device={device}
      currentDevice={currentDevice}
      connectedDevices={connectedDevices}
      participantsByThread={participantsByThread}
      ready={ready}
      reconnecting={reconnecting}
      status={status}
      copiedId={copiedId}
      onCopy={copy}
      models={models}
      reasoning={reasoning}
      onReasoningChange={selectReasoning}
      permMode={permMode}
      onPermModeChange={selectPermMode}
      cwd={cwd}
      knownCwds={knownCwds}
      branch={branch}
      onSelectCwd={sendSetCwd}
      onCreateProject={() => setCreateProjectOpen(true)}
      onOpenFile={openFileInPanel}
      sendRaw={sendRaw}
      primary={primary}
      registerSecondary={registerSecondary}
      registerPrimaryRefreshLatest={registerPrimaryRefreshLatest}
      addToChatFnsRef={addToChatFnsRef}
      onFocusPane={(paneId) => setLayoutState((l) => setFocus(l, paneId))}
      onClosePane={(paneId) => setLayoutState((l) => removePane(l, paneId))}
      t={t}
    />
  );

  const automationView = automationViews[JSON.stringify([device, thread])] ?? null;
  const rightPanelProps = {
    automation: automationView,
    visible: panelOpen,
    changes,
    diffs,
    connected: ready,
    info: { device, cwd, branch, model, thread },
    threadKey: device && thread ? device + ":" + thread : "",
    fileStates,
    onRefresh: requestChanges,
    onRequestDiff: requestDiff,
    onRequestFile: requestFileRead,
    onSearchFiles: requestFileSearch,
    onAddToChat: insertIntoFocusedComposer,
    onHide: togglePanel,
    openFileSignal,
    panelFull,
    onSetDock: setDock,
    onToggleFull: togglePanelFull,
  };

  const panelHandle = !isNarrow && (
    <AgentPanelResizeHandle
      key="handle"
      panelOpen={panelOpen}
      panelFull={panelFull}
      verticalDock={verticalDock}
      panelDragging={panelDragging}
      panelWidthRef={panelWidthRef}
      onDraggingChange={setPanelDragging}
      ariaLabel={t("agent.paneArrangement")}
    />
  );

  const panelElement = !isNarrow && (
    <Panel
      key="panel"
      ref={rightPanelRef}
      id="agent-right-panel"
      order={panelBefore ? 1 : 2}
      collapsible
      collapsedSize={0}
      defaultSize={
        panelOpen
          ? Math.min(100 - panelMinPct, Math.max(panelMinPct, panelWidthRef.current))
          : 0
      }
      minSize={panelMinPct}
      maxSize={panelFull && panelOpen && !routeBlocked ? 100 : 100 - panelMinPct}
      onResize={(size) => {
        if (size > 0) panelWidthRef.current = size;
      }}
      className={cn(
        "min-w-0 overflow-clip transition-[flex-grow,flex-basis]",
        PANEL_TRANSITION_CLASS,
      )}
    >
      <div className={cn("h-full", routeBlocked && "invisible")} inert={routeBlocked}>
        <AgentRightPanel {...rightPanelProps} />
      </div>
    </Panel>
  );

  const dockSlot = (
    <Fragment key="dock">
      {panelBefore ? panelElement : panelHandle}
      {panelBefore ? panelHandle : panelElement}
    </Fragment>
  );

  const {
    onInsetTouchStart,
    onInsetTouchMove,
    onInsetTouchEnd,
    onPanelTouchStart,
    onPanelTouchMove,
    onPanelTouchEnd,
  } = useSwipeGestures({
    device,
    threadRef,
    sidebarOpen,
    panelOpen,
    setSidebarOpen,
    setPanelOpen,
    dismissedAutomationPanelsRef,
  });

  const closeSidebar = () => setSidebarOpen(false);
  const commitSidebarWidth = () => {
    setSidebarWidth((w) => {
      localStorage.setItem(SIDEBAR_WIDTH_KEY, String(Math.round(w)));
      return w;
    });
  };

  const pinSidebarThread = (th: ThreadInfo & { device: string }) => {
    const id = crypto.randomUUID();
    if (sendRaw({ op: "pin_thread", id, device: th.device, thread: th.id, pinned: !th.pinnedAt })) {
      pendingRenameRef.current.set(JSON.stringify([th.device, th.id]), { id });
    } else setManagementError(t("common.disconnected"));
  };

  const requestNewThread = (): boolean => {
    if (wsRef.current?.readyState !== WebSocket.OPEN) return false;
    newThread();
    return true;
  };

  const participantKey = JSON.stringify([device, thread]);

  return (
    <div className="relative flex h-full overflow-hidden [--agent-mobile-sidebar-width:min(calc(100vw_-_48px),360px)]">
      <div
        aria-hidden
        style={{ "--sidebar-w": `${sidebarWidth}px` } as CSSProperties}
        className={cn(
          "hidden shrink-0 md:block",
          transitionsReady && !sidebarDragging
            ? "transition-[width] duration-200 ease-linear motion-reduce:transition-none"
            : "transition-none",
          sidebarOpen ? "md:w-[var(--sidebar-w)]" : "md:w-0",
        )}
      />
      {isNarrow && (
        <button
          type="button"
          aria-label={t("common.close")}
          tabIndex={sidebarOpen ? 0 : -1}
          aria-hidden={!sidebarOpen}
          className={cn(
            "absolute inset-0 z-10 border-0 bg-transparent p-0",
            transitionsReady &&
              "[transition:opacity_220ms_cubic-bezier(0.32,0.72,0,1),translate_220ms_cubic-bezier(0.32,0.72,0,1)] motion-reduce:transition-none",
            sidebarOpen
              ? "translate-x-[var(--agent-mobile-sidebar-width)] opacity-100"
              : "pointer-events-none opacity-0",
          )}
          onClick={closeSidebar}
        />
      )}
      <ThreadSidebar
        devices={devices}
        allThreads={allThreads}
        threads={threads}
        device={device}
        currentDevice={currentDevice}
        open={sidebarOpen}
        width={sidebarWidth}
        dragging={sidebarDragging}
        transitionsReady={transitionsReady}
        narrow={isNarrow}
        coarse={isCoarse}
        status={status}
        authed={authed}
        ready={ready}
        openThreadIds={openThreadIds}
        renamingId={renamingId}
        managementError={deleteTarget ? "" : managementError}
        suppressClickRef={suppressClickRef}
        onSelectThread={navigateThread}
        onRowPointerDown={onRowPointerDown}
        onRenameThread={renameThread}
        onRenameChange={setRenamingId}
        onPinThread={pinSidebarThread}
        onDeleteThread={setDeleteTarget}
        onNewThread={requestNewThread}
        onReconnect={manualReconnect}
        onSelectDevice={setDevice}
        onClose={closeSidebar}
        onResize={setSidebarWidth}
        onResizeCommit={commitSidebarWidth}
        onDraggingChange={setSidebarDragging}
      />

      <div
        ref={panelSizingRef}
        inert={isNarrow && sidebarOpen}
        className={cn(
          "h-full min-w-0 flex-1",
          transitionsReady &&
            !sidebarDragging &&
            isNarrow &&
            "[transition:translate_220ms_cubic-bezier(0.32,0.72,0,1)] motion-reduce:transition-none",
          isNarrow && panelOpen && !routeBlocked
            ? "-translate-x-full"
            : isNarrow && sidebarOpen
              ? "translate-x-[var(--agent-mobile-sidebar-width)]"
              : "",
        )}
        style={
          {
            overflow: "clip",
            "--panel-collapse-duration": transitionsReady && !panelDragging ? "220ms" : "0ms",
          } as CSSProperties
        }
        onTouchStart={onInsetTouchStart}
        onTouchMove={onInsetTouchMove}
        onTouchEnd={onInsetTouchEnd}
      >
        <PanelGroup
          direction={verticalDock ? "vertical" : "horizontal"}
          className="@container h-full w-full"
          style={{ overflow: "clip" }}
        >
          {panelBefore && dockSlot}
          <Panel
            key="main"
            id="agent-main-panel"
            order={panelBefore ? 2 : 1}
            minSize={panelMinPct}
            className={cn(
              "min-w-0 overflow-clip transition-[flex-grow,flex-basis]",
              PANEL_TRANSITION_CLASS,
              panelFull && panelOpen && !isNarrow && !routeBlocked && "hidden",
            )}
          >
            <div className="flex h-full min-h-0 min-w-0 flex-1 flex-col bg-background">
              <AgentHeader
                device={device}
                thread={thread}
                currentThreadTitle={currentThreadTitle}
                status={status}
                reconnecting={reconnecting}
                ready={ready}
                routeBlocked={routeBlocked}
                singlePane={countPanes(layout.root) === 1}
                sidebarOpen={sidebarOpen}
                panelOpen={panelOpen}
                participants={participantsByThread[participantKey] ?? []}
                participantError={participantErrors[participantKey] ?? ""}
                primaryOps={primary.ops}
                copiedId={copiedId}
                notificationPermission={notificationPermission}
                sendRaw={sendRaw}
                onOpenSidebar={() => setSidebarOpen(true)}
                onRefreshParticipants={() => {
                  sendRaw({ op: "participants", mode: "list", thread });
                }}
                onUpdateParticipant={(mode, target, password, nextCwd) => {
                  const id = `participants_${++requestSeqRef.current}`;
                  if (password) participantPasswordsRef.current.set(id, { device: target, password });
                  if (
                    !sendRaw({
                      op: "participants",
                      mode,
                      thread,
                      id,
                      device: target,
                      password,
                      path: nextCwd,
                    })
                  ) {
                    participantPasswordsRef.current.delete(id);
                  }
                }}
                onRefreshLatest={() => primaryRefreshLatestRef.current?.()}
                onCopyLink={(url) => copy("conversation-link", url)}
                onEnableNotifications={enableWebNotifications}
                onOpenRename={openRenameDialog}
                onRequestDelete={() =>
                  setDeleteTarget({
                    id: thread,
                    device,
                    title: currentThreadTitle,
                    running: primary.state.running,
                  })
                }
                onManualReconnect={manualReconnect}
                onTogglePanel={togglePanel}
                t={t}
              />
              {status === "disconnected" && authError && (
                <AgentConnectionError message={authError} t={t} />
              )}

              {routeBlocked || routeError ? (
                <div
                  role={routeState === "missing" || routeError ? "alert" : "status"}
                  className="flex min-h-0 flex-1 flex-col items-center justify-center gap-3 p-6 text-sm text-muted-foreground"
                >
                  <p>
                    {routeError ||
                      (routeState === "missing"
                        ? t("agent.threadUnavailable", {
                            thread: route.thread,
                            device: route.device,
                          })
                        : t("common.loading"))}
                  </p>
                  {(routeState === "missing" || routeError) && (
                    <Button variant="outline" onClick={() => navigateThread(route.device)}>
                      {t("agent.openDevice")}
                    </Button>
                  )}
                </div>
              ) : (
                <SplitContainer
                  root={layout.root}
                  renderPane={renderPane}
                  onResize={onSplitResize}
                  compact={
                    isNarrow && countPanes(layout.root) > 1
                      ? {
                          activePaneId: layout.focusedPaneId,
                          onSelect: (id) => setLayoutState((value) => setFocus(value, id)),
                          labelForPane: (pane) =>
                            (pane.threadId ?? thread) === thread
                              ? currentThreadTitle
                              : threads.find((item) => item.id === pane.threadId)?.title ||
                                t("agent.newThread"),
                          label: t("agent.splitConversations"),
                        }
                      : undefined
                  }
                />
              )}

              <AgentDialogs
                device={device}
                thread={thread}
                cwd={cwd}
                ready={ready}
                authing={status === "authing"}
                authError={authError}
                renameTarget={renameTarget}
                renameOpen={renameOpen}
                deleteTarget={deleteTarget}
                deleteBusy={deleteBusy}
                managementError={managementError}
                createProjectOpen={createProjectOpen}
                onRenameCommit={renameThread}
                onCloseRename={() => setRenameOpen(false)}
                onCloseDelete={() => {
                  setDeleteTarget(null);
                  setManagementError("");
                }}
                onConfirmDelete={confirmDeleteThread}
                onCreateProjectOpenChange={setCreateProjectOpen}
                listDir={listDir}
                mkdirDir={mkdirDir}
                onSubmitCwd={sendSetCwd}
                onSubmitPassword={submitPassword}
                onCancelPassword={() => {
                  setAuthError("");
                  disconnect();
                }}
                t={t}
              />
            </div>
          </Panel>
          {!panelBefore && dockSlot}
        </PanelGroup>
      </div>

      {isNarrow && (
        <AgentCompactPanelShelf
          panelOpen={panelOpen}
          panelTouched={panelTouched}
          routeBlocked={routeBlocked}
          transitionsReady={transitionsReady}
          rightPanelProps={rightPanelProps}
          onTouchStart={onPanelTouchStart}
          onTouchMove={onPanelTouchMove}
          onTouchEnd={onPanelTouchEnd}
        />
      )}

      <AgentDragOverlays drag={drag} dropHover={dropHover} />

      <DesktopCastFloat
        automation={automationView}
        liveEventSeq={desktopCastSeq}
        scopeKey={participantKey}
        onDockToPanel={() => setPanelOpen(true)}
      />
    </div>
  );
}
