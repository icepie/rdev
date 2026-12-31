import { fileTreeMutation, createFileTreeRPC } from "../lib/file-tree-rpc";
import { useFilePreviewTabs } from "../lib/file-preview-tabs";
import { FilesPaneLayout } from "../components/files-pane-layout";
import { createKeyedRequest } from "../lib/keyed-request";
import { createTransferAttempts } from "../lib/file-transfer-attempts";
import {
  createFileTransferController,
  type FileTransferController,
} from "../lib/file-transfer-controller";
import { RecursiveTransferError, walkTransferFiles } from "../lib/file-transfer-route";
import { type UploadSource } from "../lib/file-integrity";
import { createRemoteFileSources } from "../lib/file-copy-source";
import { createFallbackDownloads } from "../lib/file-download-fallback";
import { createFileRTCTransfers } from "../lib/file-webrtc";
import { createDiskDownloads } from "../lib/file-download-disk";
import { createListingGuard, uploadResumeRequest } from "../lib/file-request-state";
import {
  DOWNLOAD_RETRY_MS,
  FILE_LIST_LIMIT,
  loadPersistedTasks,
  makeId,
  persistTasks,
  updateSpeed,
  type FileEntry,
  type FileTask,
  type ListView,
} from "../lib/file-task-model";
import {
  useCallback,
  useEffect,
  useRef,
  useState,
  type ChangeEvent,
  type DragEvent,
} from "react";
import { useSearchParams } from "react-router-dom";
import { useI18n } from "../lib/i18n";
import { useDevices } from "../lib/devices";
import { wsURL, deviceAuthBypassed, getDevicePassword } from "../lib/api";
import { useServerCapabilities } from "../lib/server-capabilities";
import { SplitPageShell, MobileSidebarTrigger } from "../components/split-layout";
import { DeviceDropTarget } from "../components/device-rail";
import { TooltipProvider } from "../components/tooltip";
import {
  FILE_DRAG_MIME,
  TASKS_KEY,
  type FilesPaneApi,
  type PaneDragItem,
} from "./files/types";
import { FilesToolbar } from "./files/FilesToolbar";
import { FilesWorkspace } from "./files/FilesWorkspace";
import { FilesDialogs } from "./files/FilesDialogs";
import { handleFilesTextMessage, type ListWaiter } from "./files/handleFilesMessage";
import { runFileTaskAction } from "./files/taskActions";

export { FILE_DRAG_MIME, type FilesPaneApi, type PaneDragItem };

const EMPTY_PARAMS = new URLSearchParams();

/* One file-browser instance = one split leaf. Only the primary (first) pane
 * syncs ?device= to the URL and loads/persists the transfer-task list, so
 * sibling panes never fight over shared storage. */
export function FilesBrowser({
  primary,
  deviceRequest,
  onDeviceChange,
  leafId,
  panesRef,
}: {
  primary: boolean;
  onDeviceChange?: (device: string) => void;
  deviceRequest?: { id: string; seq: number };
  leafId: number;
  panesRef: { current: Map<number, FilesPaneApi> };
}) {
  const { devicePasswordInputsHidden } = useServerCapabilities();
  const { t } = useI18n();
  const { devices } = useDevices();
  const [urlParams, setUrlParams] = useSearchParams();
  const searchParams = primary ? urlParams : EMPTY_PARAMS;

  const [device, setDeviceState] = useState("");
  useEffect(() => {
    onDeviceChange?.(device);
  }, [device, onDeviceChange]);
  const previews = useFilePreviewTabs(t("files.previewTimeout"));
  const { accept: acceptPreview, reset: closePreview, failPending: failPreviews } = previews;
  const [treeRevision, setTreeRevision] = useState(0);
  const [details, setDetails] = useState(false);
  const [showEditor, setShowEditor] = useState(false);
  const [pathInput, setPathInput] = useState("");
  const [entries, setEntries] = useState<FileEntry[]>([]);
  const [listView, setListView] = useState<ListView>({ truncated: false, shown: 0, total: 0 });
  const [tasksOpen, setTasksOpen] = useState(false);
  const [dragging, setDragging] = useState(false);
  const [alertMsg, setAlertMsg] = useState("");
  const [pwDialog, setPwDialog] = useState<{ deviceId: string; message: string } | null>(null);
  const [pwValue, setPwValue] = useState("");
  const [, setTasksTick] = useState(0);

  /* Refs: mutable transfer/listing state shared with WS handlers. */
  const wsRef = useRef<WebSocket | null>(null);
  const sendQueueRef = useRef<string[]>([]);
  const reconnectDelayRef = useRef(1000);
  const reconnectTimerRef = useRef(0);
  const tasksRef = useRef<Map<string, FileTask> | null>(null);
  if (!tasksRef.current)
    tasksRef.current = primary ? loadPersistedTasks(TASKS_KEY, t("files.reselect")) : new Map();
  const tasks = tasksRef.current;
  const transferAttempts = useRef(createTransferAttempts(makeId));
  const fileRTC = useRef(createFileRTCTransfers());
  const diskDownloads = useRef(createDiskDownloads());
  const fallbackDownloads = useRef(createFallbackDownloads());
  const directBinary = useRef<(frame: ArrayBuffer) => void>(() => {});
  const filesByTaskRef = useRef(new Map<string, UploadSource & { name: string }>());
  const copySources = useRef(
    createRemoteFileSources((message) => {
      const socket = wsRef.current;
      if (!socket || socket.readyState !== WebSocket.OPEN) {
        throw new Error("Copy source disconnected");
      }
      socket.send(JSON.stringify(message));
    }, makeId),
  );
  const currentPathRef = useRef("");
  const directoryReadyRef = useRef(false);
  const parentPathRef = useRef("");
  const listingGuard = useRef(createListingGuard());
  const listOffsetRef = useRef(0);
  const listTotalRef = useRef(0);
  const listTruncatedRef = useRef(false);
  const uploadRunsRef = useRef(new Map<string, AbortController>());
  const activeDeviceRef = useRef("");
  const listedForRef = useRef("");
  const devicesRef = useRef(devices);
  devicesRef.current = devices;
  const tRef = useRef(t);
  tRef.current = t;
  const pwReqRef = useRef<{ deviceId: string; resolve: (pw: string | null) => void } | null>(null);
  const connectionEpoch = useRef(0);
  const authRequests = useRef(createKeyedRequest<boolean>());
  const authWaitersRef = useRef(
    new Map<string, { resolve: (ok: boolean) => void; pw: string; timer: number }>(),
  );
  const listWaitersRef = useRef(new Map<string, ListWaiter>());
  const directoryWaiters = useRef(
    new Map<string, { resolve(): void; reject(error: Error): void }>(),
  );
  const fileInputRef = useRef<HTMLInputElement>(null);
  const reselectTaskRef = useRef<string | null>(null);
  const uploadDestinationRef = useRef<{ device: string; path: string } | null>(null);
  useEffect(() => {
    const input = fileInputRef.current;
    const canceled = () => {
      reselectTaskRef.current = null;
      uploadDestinationRef.current = null;
    };
    input?.addEventListener("cancel", canceled);
    return () => input?.removeEventListener("cancel", canceled);
  }, []);
  const listRef = useRef<(path: string, append?: boolean) => Promise<void>>(
    () => Promise.resolve(),
  );

  const progressDirty = useRef(false);
  const bump = useCallback(() => setTasksTick((n) => n + 1), []);
  const saveTasks = useCallback(() => {
    fallbackDownloads.current.reconcile(tasksRef.current!);
    if (primary) persistTasks(TASKS_KEY, tasksRef.current!);
    progressDirty.current = false;
  }, [primary]);

  /* ── WS plumbing & auth ── */

  const send = useCallback((msg: Record<string, unknown>) => {
    const payload = JSON.stringify(msg);
    const ws = wsRef.current;
    if (ws && ws.readyState === WebSocket.OPEN) ws.send(payload);
    else sendQueueRef.current.push(payload);
  }, []);

  const requestDevicePassword = useCallback(
    (deviceId: string, message: string): Promise<string | null> => {
      const saved = getDevicePassword(deviceId);
      if (saved) return Promise.resolve(saved);
      const { promise, resolve } = Promise.withResolvers<string | null>();
      if (pwReqRef.current) pwReqRef.current.resolve(null);
      pwReqRef.current = { deviceId, resolve };
      setPwDialog({ deviceId, message });
      return promise;
    },
    [],
  );

  const ensureAuth = useCallback(
    (deviceId: string): Promise<boolean> =>
      authRequests.current(deviceId, async () => {
        const epoch = connectionEpoch.current;
        const socket = wsRef.current;
        const connected = () =>
          epoch === connectionEpoch.current &&
          socket === wsRef.current &&
          socket?.readyState === WebSocket.OPEN;
        if (!connected()) return false;
        const dev = devicesRef.current.find((d) => d.id === deviceId);
        if (!dev || !dev.hasPassword) return true;
        const bypassed = await deviceAuthBypassed();
        if (!connected()) return false;
        if (bypassed) return true;
        const pw = await requestDevicePassword(
          deviceId,
          tRef.current("files.authRequired", { id: deviceId }),
        );
        if (!pw || !connected()) return false;
        send({ op: "auth", deviceId, password: pw });
        const { promise, resolve } = Promise.withResolvers<boolean>();
        const timer = window.setTimeout(() => {
          authWaitersRef.current.delete(deviceId);
          resolve(false);
        }, 30000);
        authWaitersRef.current.set(deviceId, { resolve, pw, timer });
        return promise;
      }),
    [requestDevicePassword, send],
  );

  const requireConnectedDevice = useCallback(
    async (targetDevice: string): Promise<void> => {
      const socket = wsRef.current;
      const epoch = connectionEpoch.current;
      if (!targetDevice || socket?.readyState !== WebSocket.OPEN) {
        throw new Error(tRef.current("files.connectionLost"));
      }
      const authorized = await ensureAuth(targetDevice);
      if (
        epoch !== connectionEpoch.current ||
        socket !== wsRef.current ||
        socket.readyState !== WebSocket.OPEN
      ) {
        throw new Error(tRef.current("files.connectionLost"));
      }
      if (!authorized) throw new Error(tRef.current("files.authCanceled"));
    },
    [ensureAuth],
  );

  /* Shared transfer session; the callbacks carry this page's bookkeeping. */
  const transferRef = useRef<FileTransferController | null>(null);
  if (!transferRef.current) {
    transferRef.current = createFileTransferController(
      {
        attempts: transferAttempts,
        rtc: fileRTC,
        disk: diskDownloads,
        fallback: fallbackDownloads,
        uploadRuns: uploadRunsRef,
        directBinary,
        filesByTask: filesByTaskRef,
        progressDirty,
      },
      {
        send,
        sendUploadEnd: (_task, message) => {
          send(message);
          return true;
        },
        socket: () => wsRef.current,
        tasks: () => tasksRef.current!,
        saveTasks,
        bump,
        t: () => tRef.current,
        connectionGuard: () => {
          const epoch = connectionEpoch.current;
          return () => epoch === connectionEpoch.current;
        },
        authorize: (task) => requireConnectedDevice(task.device),
        onPhase: (task, wireId, phase) => {
          transferAttempts.current.phase(task.id, wireId, phase);
        },
        onProgress: (task, wireId) => {
          transferAttempts.current.progress(task.id, wireId);
        },
        claimBinary: (frame) => copySources.current.binary(frame),
        startFailed: (task, wireId, error) => {
          fileRTC.current.close(wireId);
          task.status = "failed";
          task.message =
            error === undefined
              ? tRef.current("files.connectionLost")
              : error instanceof Error
                ? error.message
                : String(error);
          saveTasks();
          bump();
        },
        diskChunkFailed: (task, _wireId, error) => {
          task.status = "failed";
          task.message = error instanceof Error ? error.message : String(error);
          diskDownloads.current.abort(task.id);
          saveTasks();
          bump();
        },
        uploadSettled: (task) => {
          if (
            task.device === activeDeviceRef.current &&
            task.parentPath === currentPathRef.current
          ) {
            void listRef.current(currentPathRef.current);
          }
        },
      },
    );
  }
  const transfer = transferRef.current;

  const openPreview = useCallback(
    (path: string, refresh = false) => {
      const targetDevice = activeDeviceRef.current;
      setShowEditor(true);
      previews.open(
        targetDevice,
        path,
        async (id) => {
          await requireConnectedDevice(targetDevice);
          if (activeDeviceRef.current !== targetDevice) {
            throw new Error(tRef.current("files.connectionLost"));
          }
          send({ op: "read", deviceId: targetDevice, requestId: id, path });
        },
        refresh,
      );
    },
    [requireConnectedDevice, send, previews.open],
  );

  const startUpload = useCallback(
    (
      file: UploadSource & { name: string },
      destDir?: string,
      activeDevice = activeDeviceRef.current,
    ) => {
      transfer.startUpload(file, destDir ?? currentPathRef.current, activeDevice);
    },
    [transfer],
  );

  /* ── WS message handlers & lifecycle ── */

  const treeRPC = useRef<ReturnType<typeof createFileTreeRPC> | null>(null);
  if (!treeRPC.current) {
    treeRPC.current = createFileTreeRPC((message) => {
      const ws = wsRef.current;
      if (!ws || ws.readyState !== WebSocket.OPEN) return false;
      ws.send(JSON.stringify(message));
      return true;
    });
  }
  useEffect(() => () => treeRPC.current?.cancel(), [device]);

  const onText = useCallback(
    (msg: Record<string, unknown>) => {
      handleFilesTextMessage(msg, {
        copySources,
        fileRTC,
        treeRPC,
        authWaitersRef,
        directoryWaiters,
        listWaitersRef,
        listingGuard,
        currentPathRef,
        directoryReadyRef,
        parentPathRef,
        listOffsetRef,
        listTotalRef,
        listTruncatedRef,
        tasksRef,
        transferAttempts,
        filesByTaskRef,
        transfer,
        acceptPreview,
        send,
        saveTasks,
        bump,
        setAlertMsg,
        setEntries,
        setPathInput,
        setTreeRevision,
        setListView,
        t: () => tRef.current,
      });
    },
    [saveTasks, bump, transfer, acceptPreview, send],
  );

  directBinary.current = (frame) => transfer.onBinary(frame, true);

  /* Single shared /files socket with exponential-backoff reconnect. */
  useEffect(() => {
    let disposed = false;
    const nextDelay = () => {
      const base = reconnectDelayRef.current;
      reconnectDelayRef.current = Math.min(30000, reconnectDelayRef.current * 2);
      const spread = Math.max(1, Math.floor(base / 5));
      return base - spread + Math.floor(Math.random() * (spread * 2 + 1));
    };
    const endPendingRequests = () => {
      if (!disposed) failPreviews(tRef.current("files.connectionLost"));
      connectionEpoch.current++;
      pwReqRef.current?.resolve(null);
      pwReqRef.current = null;
      if (!disposed) setPwDialog(null);
      treeRPC.current?.cancel();
      for (const waiter of listWaitersRef.current.values()) {
        waiter.reject(new Error(tRef.current("files.connectionLost")));
      }
      listWaitersRef.current.clear();
      for (const waiter of directoryWaiters.current.values()) {
        waiter.reject(new Error(tRef.current("files.connectionLost")));
      }
      directoryWaiters.current.clear();
      for (const waiter of authWaitersRef.current.values()) {
        window.clearTimeout(waiter.timer);
        waiter.resolve(false);
      }
      authWaitersRef.current.clear();
    };
    const connect = () => {
      if (disposed) return;
      window.clearTimeout(reconnectTimerRef.current);
      const ws = new WebSocket(wsURL("/files"));
      ws.binaryType = "arraybuffer";
      wsRef.current = ws;
      ws.onopen = () => {
        if (disposed || wsRef.current !== ws) return;
        reconnectDelayRef.current = 1000;
        const queue = sendQueueRef.current;
        while (queue.length && ws.readyState === WebSocket.OPEN) ws.send(queue.shift()!);
        tasksRef.current!.forEach((task) => {
          if (task.dir === "download" && task.status === "running" && !task.saved) {
            transfer.resumeDownload(task, task.done || 0, tRef.current("files.resuming"));
          }
        });
        if (activeDeviceRef.current) void listRef.current(currentPathRef.current);
      };
      ws.onmessage = (evt) => {
        if (disposed || wsRef.current !== ws) return;
        if (evt.data instanceof ArrayBuffer) return transfer.onBinary(evt.data);
        if (evt.data instanceof Blob) {
          void evt.data.arrayBuffer().then((data) => {
            if (!disposed && wsRef.current === ws) transfer.onBinary(data);
          });
          return;
        }
        try {
          onText(JSON.parse(String(evt.data)));
        } catch {
          /* ignore malformed frames */
        }
      };
      ws.onclose = () => {
        if (disposed || wsRef.current !== ws) return;
        wsRef.current = null;
        copySources.current.clear();
        fileRTC.current.clear();
        sendQueueRef.current = [];
        endPendingRequests();
        listingGuard.current.invalidate();
        directoryReadyRef.current = false;
        setListView((previous) => ({
          ...previous,
          notice: tRef.current("files.connectionLost"),
        }));
        tasksRef.current!.forEach((task) => {
          if (task.dir === "upload" && (task.status === "running" || task.status === "queued")) {
            transfer.stopUpload(task);
            task.status = "failed";
            task.message = tRef.current("files.disconnected");
          }
        });
        saveTasks();
        bump();
        window.clearTimeout(reconnectTimerRef.current);
        reconnectTimerRef.current = window.setTimeout(connect, nextDelay());
      };
    };
    connect();
    return () => {
      disposed = true;
      fileRTC.current.clear();
      copySources.current.clear();
      endPendingRequests();
      uploadRunsRef.current.forEach((controller) => controller.abort());
      uploadRunsRef.current.clear();
      window.clearTimeout(reconnectTimerRef.current);
      const ws = wsRef.current;
      if (ws) {
        ws.onclose = null;
        ws.close();
        wsRef.current = null;
      }
      diskDownloads.current.clear();
      fallbackDownloads.current.clear();
    };
  }, [onText, transfer, saveTasks, bump, ensureAuth, failPreviews]);

  /* Progress sampling & download stall recovery */
  useEffect(() => {
    const timer = window.setInterval(() => {
      const now = Date.now();
      let running = false;
      tasksRef.current!.forEach((task) => {
        if (task.status === "running") {
          running = true;
          updateSpeed(task);
        }
        if (
          wsRef.current?.readyState === WebSocket.OPEN &&
          !fileRTC.current.direct(transferAttempts.current.current(task.id)) &&
          task.dir === "download" &&
          task.status === "running" &&
          !task.saved &&
          !diskDownloads.current.get(task.id)?.busy &&
          transferAttempts.current.expired(task.id, now) &&
          now - (task.lastRequested || 0) > DOWNLOAD_RETRY_MS
        ) {
          transfer.resumeDownload(task, task.done || 0, tRef.current("files.resuming"));
        }
      });
      if (progressDirty.current) saveTasks();
      if (running) bump();
    }, 500);
    const flush = () => {
      if (progressDirty.current) saveTasks();
    };
    window.addEventListener("pagehide", flush);
    return () => {
      window.clearInterval(timer);
      window.removeEventListener("pagehide", flush);
      flush();
    };
  }, [transfer, bump, saveTasks]);

  /* ── Directory listing & cross-pane transfer ── */

  const list = useCallback(
    async (path: string, append = false) => {
      const activeDevice = activeDeviceRef.current;
      const requestId = makeId();
      const offset = append ? listOffsetRef.current : 0;
      if (!append) directoryReadyRef.current = false;
      listingGuard.current.begin(requestId, offset);
      if (
        !activeDevice ||
        !(await ensureAuth(activeDevice)) ||
        !listingGuard.current.accepts(requestId) ||
        activeDeviceRef.current !== activeDevice
      ) {
        return;
      }
      const targetPath = append ? currentPathRef.current : path;
      if (!append && targetPath !== currentPathRef.current) {
        setEntries([]);
        listOffsetRef.current = 0;
        listTotalRef.current = 0;
        listTruncatedRef.current = false;
        setListView({
          notice: tRef.current("common.connecting"),
          truncated: false,
          shown: 0,
          total: 0,
        });
      }
      send({
        op: "list",
        deviceId: activeDevice,
        requestId,
        path: targetPath,
        offset,
        limit: FILE_LIST_LIMIT,
      });
    },
    [ensureAuth, send],
  );
  listRef.current = list;

  const setDevice = useCallback(
    (id: string) => {
      if (activeDeviceRef.current !== id) {
        closePreview();
        listingGuard.current.invalidate();
        directoryReadyRef.current = false;
        listedForRef.current = "";
        currentPathRef.current = "";
        parentPathRef.current = "";
        listOffsetRef.current = 0;
        listTotalRef.current = 0;
        listTruncatedRef.current = false;
        setEntries([]);
        setPathInput("");
        setListView({ truncated: false, shown: 0, total: 0 });
      }
      setDeviceState(id);
      activeDeviceRef.current = id;
      if (primary) {
        setUrlParams(
          (prev) => {
            const next = new URLSearchParams(prev);
            if (id) next.set("device", id);
            else next.delete("device");
            return next;
          },
          { replace: true },
        );
      }
      if (id && listedForRef.current !== id) {
        listedForRef.current = id;
        currentPathRef.current = "";
        parentPathRef.current = "";
        listOffsetRef.current = 0;
        listTotalRef.current = 0;
        listTruncatedRef.current = false;
        void list("");
      }
    },
    [list, primary, setUrlParams, closePreview],
  );

  const listDirAll = useCallback(
    async (path: string, activeDevice: string): Promise<FileEntry[]> => {
      await requireConnectedDevice(activeDevice);
      const requestId = makeId();
      const { promise, resolve, reject } = Promise.withResolvers<FileEntry[]>();
      const timer = window.setTimeout(() => {
        const w = listWaitersRef.current.get(requestId);
        listWaitersRef.current.delete(requestId);
        w?.reject(new Error("timeout"));
      }, 30000);
      listWaitersRef.current.set(requestId, {
        path,
        device: activeDevice,
        entries: [],
        resolve: (v) => {
          window.clearTimeout(timer);
          resolve(v);
        },
        reject: (e) => {
          window.clearTimeout(timer);
          reject(e);
        },
      });
      send({
        op: "list",
        deviceId: activeDevice,
        requestId,
        path,
        offset: 0,
        limit: FILE_LIST_LIMIT,
      });
      return promise;
    },
    [requireConnectedDevice, send],
  );

  const loadTreeDirectory = useCallback((path: string) => listDirAll(path, device), [listDirAll, device]);

  const createDirectory = useCallback(
    async (path: string, targetDevice: string): Promise<void> => {
      await requireConnectedDevice(targetDevice);
      const requestId = makeId();
      const { promise, resolve, reject } = Promise.withResolvers<void>();
      const timer = window.setTimeout(() => {
        directoryWaiters.current.delete(requestId);
        reject(new Error(tRef.current("files.directoryTimeout")));
      }, 30000);
      directoryWaiters.current.set(requestId, {
        resolve: () => {
          window.clearTimeout(timer);
          resolve();
        },
        reject: (error) => {
          window.clearTimeout(timer);
          reject(error);
        },
      });
      send({ op: "mkdir", requestId, deviceId: targetDevice, path });
      await promise;
      if (activeDeviceRef.current === targetDevice) void listRef.current(currentPathRef.current);
    },
    [requireConnectedDevice, send],
  );

  const transferItemsTo = useCallback(
    async (targetLeaf: number, items: PaneDragItem[]) => {
      const target = panesRef.current.get(targetLeaf);
      if (!target || !target.deviceId()) {
        setAlertMsg(tRef.current("files.transferNoTarget"));
        return;
      }
      if (!target.directoryReady()) {
        setAlertMsg(tRef.current("files.transferTargetNotReady"));
        return;
      }
      const sourceDevice = activeDeviceRef.current;
      const destination = {
        targetLeaf,
        device: target.deviceId(),
        parentDir: target.currentPath(),
      };
      try {
        if (!sourceDevice) return;
        await walkTransferFiles(items, sourceDevice, destination, {
          list: listDirAll,
          mkdir: (path, targetDevice) => target.createDirectory(path, targetDevice),
          download: async (item, targetDevice, xfer) => {
            await requireConnectedDevice(targetDevice);
            const source = await copySources.current.open(
              targetDevice,
              item.path,
              item.name,
              new AbortController().signal,
            );
            if (panesRef.current.get(targetLeaf) !== target) {
              throw new Error(tRef.current("files.transferNoTarget"));
            }
            target.receiveUpload(source, xfer.parentDir, xfer.device);
          },
        });
      } catch (error) {
        setAlertMsg(
          error instanceof RecursiveTransferError
            ? tRef.current("files.transferIntoSelf")
            : error instanceof Error
              ? error.message
              : String(error),
        );
      }
    },
    [panesRef, listDirAll, requireConnectedDevice],
  );

  useEffect(() => {
    panesRef.current.set(leafId, {
      deviceId: () => activeDeviceRef.current,
      currentPath: () => currentPathRef.current,
      directoryReady: () => directoryReadyRef.current,
      transferItemsTo,
      receiveUpload: startUpload,
      createDirectory,
    });
    return () => {
      panesRef.current.delete(leafId);
    };
  }, [leafId, panesRef, transferItemsTo, startUpload, createDirectory]);

  useEffect(() => {
    if (deviceRequest) setDevice(deviceRequest.id);
  }, [deviceRequest, setDevice]);

  useEffect(() => {
    if (!devices.length) return;
    const preselect = searchParams.get("device") || "";
    if (device && devices.some((d) => d.id === device)) return;
    if (preselect && devices.some((d) => d.id === preselect)) {
      setDevice(preselect);
    } else if (device) {
      setDevice("");
    }
  }, [devices, device, searchParams, setDevice]);

  const taskAction = useCallback(
    (task: FileTask, act: "pause" | "resume" | "cancel" | "clear") => {
      runFileTaskAction(task, act, {
        tasksRef,
        transferAttempts,
        fileRTC,
        diskDownloads,
        filesByTaskRef,
        reselectTaskRef,
        fileInputRef,
        transfer,
        send,
        saveTasks,
        bump,
        t: () => tRef.current,
      });
    },
    [transfer, saveTasks, send, bump],
  );

  /* ── UI handlers ── */

  const onFilesPicked = (e: ChangeEvent<HTMLInputElement>) => {
    const files = [...(e.target.files || [])];
    const taskId = reselectTaskRef.current;
    const destination = uploadDestinationRef.current;
    reselectTaskRef.current = null;
    uploadDestinationRef.current = null;
    e.target.value = "";
    if (taskId) {
      const task = tasksRef.current!.get(taskId);
      if (!task || task.status !== "failed") return;
      const request = files.length === 1 ? uploadResumeRequest(task, files[0]) : null;
      if (!request) {
        setAlertMsg(t("files.reselectMismatch"));
        return;
      }
      filesByTaskRef.current.set(task.id, files[0]);
      task.status = "queued";
      task.message = "";
      saveTasks();
      bump();
      transfer.startTransfer(task, request);
      return;
    }
    if (destination) files.forEach((file) => startUpload(file, destination.path, destination.device));
  };

  const onDrop = (e: DragEvent) => {
    e.preventDefault();
    setDragging(false);
    const raw = e.dataTransfer.getData(FILE_DRAG_MIME);
    if (raw) {
      try {
        const payload = JSON.parse(raw) as { src?: number; items?: PaneDragItem[] };
        if (payload.src != null && payload.src !== leafId && payload.items?.length) {
          void panesRef.current.get(payload.src)?.transferItemsTo(leafId, payload.items);
        }
      } catch {
        /* malformed payload: ignore */
      }
      return;
    }
    [...e.dataTransfer.files].forEach((f) => startUpload(f));
  };

  const onPaneDragOver = (e: DragEvent) => {
    if (e.dataTransfer.types.includes(FILE_DRAG_MIME)) e.preventDefault();
  };

  const submitPassword = () => {
    if (!pwDialog || !pwValue) return;
    const req = pwReqRef.current;
    pwReqRef.current = null;
    setPwDialog(null);
    req?.resolve(pwValue);
  };

  const cancelPassword = () => {
    const req = pwReqRef.current;
    pwReqRef.current = null;
    setPwDialog(null);
    req?.resolve(null);
  };

  useEffect(() => {
    if (pwDialog) setPwValue(getDevicePassword(pwDialog.deviceId));
  }, [pwDialog]);

  /* ── Render ── */

  const sortedTasks = [...tasks.values()].sort((a, b) => b.created - a.created);
  const showInfoRow =
    !listView.notice && (listView.truncated || listView.total > entries.length);
  const activeDeviceInfo = devices.find((d) => d.id === device);

  return (
    <div className="page-workspace @container/files overflow-hidden">
      <TooltipProvider delayDuration={300}>
        {!("showSaveFilePicker" in globalThis) && (
          <p className="px-3 py-1 text-xs text-muted-foreground">{t("files.blobLimit")}</p>
        )}
        <FilesToolbar
          device={device}
          deviceInfo={activeDeviceInfo}
          pathInput={pathInput}
          onPathInputChange={setPathInput}
          onNavigatePath={(path) => void list(path)}
          onUp={() => void list(parentPathRef.current || currentPathRef.current)}
          onRefresh={() => void list(currentPathRef.current)}
          onUploadClick={() => {
            reselectTaskRef.current = null;
            fileInputRef.current?.click();
          }}
          tasksOpen={tasksOpen}
          taskCount={sortedTasks.length}
          onToggleTasks={() => setTasksOpen((open) => !open)}
          t={t}
        />

        <input
          ref={fileInputRef}
          type="file"
          multiple
          className="hidden"
          onChange={onFilesPicked}
          onClick={() => {
            uploadDestinationRef.current = reselectTaskRef.current
              ? null
              : {
                  device: activeDeviceRef.current,
                  path: currentPathRef.current,
                };
          }}
        />

        <FilesWorkspace
          device={device}
          leafId={leafId}
          currentPath={currentPathRef.current}
          entries={entries}
          listView={listView}
          showInfoRow={showInfoRow}
          details={details}
          showEditor={showEditor}
          dragging={dragging}
          tasksOpen={tasksOpen}
          sortedTasks={sortedTasks}
          treeRevision={treeRevision}
          fileOperations={activeDeviceInfo?.fileOperations ?? []}
          connected={!!device && wsRef.current?.readyState === WebSocket.OPEN}
          tabs={previews.tabs}
          activeTab={previews.active}
          panesRef={panesRef}
          onSetDetails={setDetails}
          onSetShowEditor={setShowEditor}
          onSetDragging={setDragging}
          onPaneDragOver={onPaneDragOver}
          onDrop={onDrop}
          onNavigate={(path) => void list(path)}
          onLoadMore={() => void list(currentPathRef.current, true)}
          onOpenPreview={openPreview}
          onDownloadEntry={(entry) =>
            transfer.startDownload(
              entry.path,
              entry.name,
              entry.size || 0,
              activeDeviceRef.current,
            )
          }
          onDownloadTab={(tab) =>
            transfer.startDownload(
              tab.path,
              tab.path.split(/[\\/]/).pop() || "download",
              0,
              tab.device,
            )
          }
          onTreeOperation={async (op, entry, name) => {
            const mutation = fileTreeMutation(op, entry, name);
            await treeRPC.current!.request(device, mutation.op, mutation.args);
            await list(currentPathRef.current);
          }}
          onLoadTreeDirectory={loadTreeDirectory}
          onTransferItems={(id, items) => void transferItemsTo(id, items)}
          onSelectTab={previews.select}
          onCloseTab={previews.close}
          onCloseTasks={() => setTasksOpen(false)}
          onTaskAction={taskAction}
          t={t}
        />

        <FilesDialogs
          pwDialog={pwDialog}
          pwValue={pwValue}
          devicePasswordInputsHidden={devicePasswordInputsHidden}
          onPwValueChange={setPwValue}
          onSubmitPassword={submitPassword}
          onCancelPassword={cancelPassword}
          alertMsg={alertMsg}
          onClearAlert={() => setAlertMsg("")}
          t={t}
        />
      </TooltipProvider>
    </div>
  );
}

/* Keep each browser mounted while the second pane is folded, so ongoing
 * transfers and directory navigation survive layout changes. */
export function FilesPage() {
  const { t } = useI18n();
  const [paneDevices, setPaneDevices] = useState<Record<number, string>>({});
  const [focusedPane, setFocusedPane] = useState(0);
  const [secondMounted, setSecondMounted] = useState(false);
  const [secondOpen, setSecondOpen] = useState(false);
  const seqRef = useRef(0);
  const [requests, setRequests] = useState<Map<number, { id: string; seq: number }>>(new Map());
  const panesRef = useRef(new Map<number, FilesPaneApi>());

  const requestDevice = (leafId: number, deviceId: string) => {
    setFocusedPane(leafId);
    setRequests((prev) => new Map(prev).set(leafId, { id: deviceId, seq: ++seqRef.current }));
  };
  const reportFirstDevice = useCallback(
    (id: string) => setPaneDevices((prev) => (prev[0] === id ? prev : { ...prev, 0: id })),
    [],
  );
  const reportSecondDevice = useCallback(
    (id: string) => setPaneDevices((prev) => (prev[1] === id ? prev : { ...prev, 1: id })),
    [],
  );

  return (
    <SplitPageShell
      storageKey="rdev.split.files.rail"
      selectedDevice={paneDevices[focusedPane] || ""}
      onDevicePick={(id) => requestDevice(focusedPane, id)}
    >
      <FilesPaneLayout
        toolbarStart={<MobileSidebarTrigger />}
        focusedPane={focusedPane}
        onFocus={setFocusedPane}
        dragMime={FILE_DRAG_MIME}
        secondMounted={secondMounted}
        secondOpen={secondOpen}
        label={t("files.title")}
        paneLabel={(id) => t("files.pane", { number: id + 1 })}
        toggleLabel={t(secondOpen ? "files.hideSecondPane" : "files.showSecondPane")}
        onToggleSecond={() => {
          setSecondMounted(true);
          setSecondOpen(!secondOpen);
          setFocusedPane(secondOpen ? 0 : 1);
        }}
        renderPane={(leafId) => (
          <DeviceDropTarget
            className="h-full min-h-0"
            onDropDevice={(id) => requestDevice(leafId, id)}
          >
            <FilesBrowser
              onDeviceChange={leafId === 0 ? reportFirstDevice : reportSecondDevice}
              primary={leafId === 0}
              deviceRequest={requests.get(leafId)}
              leafId={leafId}
              panesRef={panesRef}
            />
          </DeviceDropTarget>
        )}
      />
    </SplitPageShell>
  );
}
