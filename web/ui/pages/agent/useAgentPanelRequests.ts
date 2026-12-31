import { useCallback, useRef, useState, type MutableRefObject } from "react";
import { createFileReadRequests } from "../../components/agent/file-read-requests";
import { takePendingResponse } from "../../components/agent/pending-response";
import { consumeChangesReply } from "../../components/agent/changes-request";
import type { DirListing } from "../../components/agent/remote-path-browser";
import { asString } from "../../components/agent/protocol";
import type { ChangesState, DiffState, FilePreviewState } from "../../components/agent/types";
import { parseChangedFiles, parseDirEntries } from "./constants";

export function useAgentPanelRequests({
  wsRef,
  requestSeqRef,
  t,
}: {
  wsRef: MutableRefObject<WebSocket | null>;
  requestSeqRef: MutableRefObject<number>;
  t: (k: string, v?: Record<string, string | number>) => string;
}) {
  /* Right-panel file preview states keyed by path (file_read op). */
  const [fileStates, setFileStates] = useState<Record<string, FilePreviewState>>({});
  const [changes, setChanges] = useState<ChangesState | null>(null);
  /* get_diff replies keyed by path (the changes deck fetches lazily per
   * expanded card); cleared with the change set. */
  const [diffs, setDiffs] = useState<Record<string, DiffState>>({});

  /* Incremented whenever the right-panel working context changes. Device
   * probes have no request id in the wire protocol, so this local epoch
   * prevents late replies from an older cwd/thread view overwriting current
   * panel state. */
  const panelRequestEpochRef = useRef(0);
  const diffRequestEpochRef = useRef(new Map<string, { epoch: number; id: string }>());
  const panelTranslatorRef = useRef(t);
  panelTranslatorRef.current = t;
  const fileRequestsRef = useRef<ReturnType<typeof createFileReadRequests> | null>(null);
  if (!fileRequestsRef.current) fileRequestsRef.current = createFileReadRequests();
  const changesRequestRef = useRef<{ epoch: number; id: string } | null>(null);

  const dirReqsRef = useRef(
    new Map<
      string,
      { resolve: (l: DirListing) => void; reject: (e: Error) => void; timer: number; id: string }
    >(),
  );
  const mkdirReqsRef = useRef(
    new Map<
      string,
      { resolve: () => void; reject: (e: Error) => void; timer: number; id: string }
    >(),
  );
  const searchReqsRef = useRef(
    new Map<
      string,
      { resolve: (files: string[]) => void; reject: (error: Error) => void; timer: number; id: string }
    >(),
  );

  const resetPanelState = useCallback(() => {
    setFileStates({});
    setChanges(null);
    setDiffs({});
    panelRequestEpochRef.current++;
    diffRequestEpochRef.current.clear();
    fileRequestsRef.current!.clear();
    changesRequestRef.current = null;
  }, []);

  const invalidateForCwdChange = useCallback(() => {
    panelRequestEpochRef.current++;
    diffRequestEpochRef.current.clear();
    fileRequestsRef.current!.clear();
    changesRequestRef.current = null;
    setFileStates({});
  }, []);

  const clearFileRequests = useCallback(() => {
    fileRequestsRef.current!.clear();
  }, []);

  const rejectPendingPanelRequests = useCallback((reason = "disconnected") => {
    const paths = fileRequestsRef.current!.clear();
    if (paths.length) {
      setFileStates((previous) => {
        const next = { ...previous };
        for (const path of paths) {
          if (next[path]?.status === "loading") {
            next[path] = {
              ...next[path],
              status: "error",
              message: panelTranslatorRef.current("agent.status.disconnected"),
            };
          }
        }
        return next;
      });
    }
    for (const [key, pending] of dirReqsRef.current) {
      window.clearTimeout(pending.timer);
      pending.reject(new Error(reason));
      dirReqsRef.current.delete(key);
    }
    for (const [key, pending] of mkdirReqsRef.current) {
      window.clearTimeout(pending.timer);
      pending.reject(new Error(reason));
      mkdirReqsRef.current.delete(key);
    }
    for (const [key, pending] of searchReqsRef.current) {
      window.clearTimeout(pending.timer);
      pending.reject(new Error(reason));
      searchReqsRef.current.delete(key);
    }
  }, []);

  const requestChanges = useCallback(() => {
    if (wsRef.current?.readyState === WebSocket.OPEN) {
      /* Patches are stale once the working tree is re-probed; expanded
       * cards re-request on the next render. */
      setDiffs({});
      const id = `changes_${++requestSeqRef.current}`;
      const epoch = panelRequestEpochRef.current;
      changesRequestRef.current = { epoch, id };
      wsRef.current.send(JSON.stringify({ op: "get_changes", id }));
    }
  }, [wsRef, requestSeqRef]);

  const requestDiff = useCallback(
    (path: string) => {
      if (wsRef.current?.readyState === WebSocket.OPEN) {
        const id = `diff_${++requestSeqRef.current}`;
        diffRequestEpochRef.current.set(path, { epoch: panelRequestEpochRef.current, id });
        wsRef.current.send(JSON.stringify({ op: "get_diff", id, path }));
      }
    },
    [wsRef, requestSeqRef],
  );

  /* Right-panel file preview: optimistic loading state, then file_read. */
  const requestFileRead = useCallback(
    (path: string) => {
      if (wsRef.current?.readyState === WebSocket.OPEN) {
        setFileStates((prev) => ({
          ...prev,
          [path]: {
            status: "loading",
            content: "",
            truncated: false,
            message: "",
          },
        }));
        const id = `file_${++requestSeqRef.current}`;
        fileRequestsRef.current!.begin(path, panelRequestEpochRef.current, id, () => {
          setFileStates((previous) =>
            previous[path]?.status === "loading"
              ? {
                  ...previous,
                  [path]: {
                    ...previous[path],
                    status: "error",
                    message: t("files.previewTimeout"),
                  },
                }
              : previous,
          );
        });
        wsRef.current.send(JSON.stringify({ op: "file_read", id, path }));
      } else {
        setFileStates((prev) => ({
          ...prev,
          [path]: {
            status: "error",
            content: "",
            truncated: false,
            message: t("agent.status.disconnected"),
          },
        }));
      }
    },
    [wsRef, requestSeqRef, t],
  );

  const requestFileSearch = useCallback(
    (q: string): Promise<string[]> => {
      const ws = wsRef.current;
      if (!ws || ws.readyState !== WebSocket.OPEN) return Promise.reject(new Error("offline"));
      const { promise, resolve, reject } = Promise.withResolvers<string[]>();
      const prev = searchReqsRef.current.get(q);
      if (prev) {
        window.clearTimeout(prev.timer);
        prev.reject(new Error("superseded"));
      }
      const id = `search_${++requestSeqRef.current}`;
      const timer = window.setTimeout(() => {
        const current = searchReqsRef.current.get(q);
        if (current?.id !== id) return;
        searchReqsRef.current.delete(q);
        reject(new Error("timeout"));
      }, 8000);
      searchReqsRef.current.set(q, { resolve, reject, timer, id });
      ws.send(JSON.stringify({ op: "search_files", id, q }));
      return promise;
    },
    [wsRef, requestSeqRef],
  );

  /* IDs correlate replies even when the server resolves an empty path to
   * cwd. Repeating a path supersedes its previous request. */
  const listDir = useCallback(
    (path: string): Promise<DirListing> => {
      const { promise, resolve, reject } = Promise.withResolvers<DirListing>();
      const ws = wsRef.current;
      if (!ws || ws.readyState !== WebSocket.OPEN) {
        reject(new Error("offline"));
        return promise;
      }
      const id = `dir_${++requestSeqRef.current}`;
      const previous = dirReqsRef.current.get(path);
      if (previous) {
        window.clearTimeout(previous.timer);
        previous.reject(new Error("superseded"));
      }
      const timer = window.setTimeout(() => {
        const current = dirReqsRef.current.get(path);
        if (current?.id !== id) return;
        dirReqsRef.current.delete(path);
        reject(new Error("timeout"));
      }, 20000);
      dirReqsRef.current.set(path, { resolve, reject, timer, id });
      ws.send(JSON.stringify({ op: "dir_list", id, path }));
      return promise;
    },
    [wsRef, requestSeqRef],
  );

  const mkdirDir = useCallback(
    (path: string): Promise<void> => {
      const { promise, resolve, reject } = Promise.withResolvers<void>();
      const ws = wsRef.current;
      if (!ws || ws.readyState !== WebSocket.OPEN) {
        reject(new Error("offline"));
        return promise;
      }
      const id = `mkdir_${++requestSeqRef.current}`;
      const previous = mkdirReqsRef.current.get(path);
      if (previous) {
        window.clearTimeout(previous.timer);
        previous.reject(new Error("superseded"));
      }
      const timer = window.setTimeout(() => {
        const current = mkdirReqsRef.current.get(path);
        if (current?.id !== id) return;
        mkdirReqsRef.current.delete(path);
        reject(new Error("timeout"));
      }, 20000);
      mkdirReqsRef.current.set(path, { resolve, reject, timer, id });
      ws.send(JSON.stringify({ op: "dir_mkdir", id, path }));
      return promise;
    },
    [wsRef, requestSeqRef],
  );

  const handlePanelMessage = useCallback((msg: Record<string, unknown>): boolean => {
    switch (msg.op) {
      /* Reply to the socket-scoped file_read op (right-panel preview). */
      case "file_content": {
        const path = asString(msg.path);
        if (!path) return true;
        const responseID = asString(msg.id);
        if (!fileRequestsRef.current!.consume(path, panelRequestEpochRef.current, responseID)) {
          return true;
        }
        const message = asString(msg.message);
        setFileStates((prev) => ({
          ...prev,
          [path]: message
            ? { status: "error", content: "", truncated: false, message }
            : {
                status: "ready",
                content: asString(msg.content),
                truncated: !!msg.truncated,
                message: "",
                encoding: asString(msg.encoding) || undefined,
                mime: asString(msg.mime) || undefined,
                previewUrl: asString(msg.previewUrl) || undefined,
              },
        }));
        return true;
      }
      /* Replies to the create-project dialog's dir_list/dir_mkdir ops. */
      case "dir_entries": {
        const path = asString(msg.path);
        const pending = takePendingResponse(dirReqsRef.current, asString(msg.id), path);
        if (!pending) return true;
        window.clearTimeout(pending.timer);
        const message = asString(msg.message);
        if (message) {
          pending.reject(new Error(message));
          return true;
        }
        const entries = parseDirEntries(msg.entries);
        const roots = (Array.isArray(msg.roots) ? msg.roots : []).flatMap((x): string[] =>
          typeof x === "string" && x ? [x] : [],
        );
        pending.resolve({ path, parent: asString(msg.parent), entries, roots });
        return true;
      }
      case "dir_mkdir": {
        const path = asString(msg.path);
        const pending = takePendingResponse(mkdirReqsRef.current, asString(msg.id), path);
        if (!pending) return true;
        window.clearTimeout(pending.timer);
        const message = asString(msg.message);
        if (message) pending.reject(new Error(message));
        else pending.resolve();
        return true;
      }
      case "changes": {
        const responseID = asString(msg.id);
        if (!consumeChangesReply(changesRequestRef, panelRequestEpochRef.current, responseID)) {
          return true;
        }
        setChanges({
          cwd: asString(msg.cwd),
          branch: asString(msg.branch),
          files: parseChangedFiles(msg.files),
          error: asString(msg.error),
        });
        return true;
      }
      case "diff": {
        const path = asString(msg.path);
        const request = diffRequestEpochRef.current.get(path);
        const responseID = asString(msg.id);
        if (
          !request ||
          request.epoch !== panelRequestEpochRef.current ||
          (responseID && request.id !== responseID)
        ) {
          return true;
        }
        setDiffs((prev) => ({
          ...prev,
          [path]: {
            path,
            diff: asString(msg.diff),
            error: asString(msg.error),
          },
        }));
        return true;
      }
      case "file_search": {
        const q = asString(msg.q);
        const pending = takePendingResponse(searchReqsRef.current, asString(msg.id), q);
        if (pending) {
          window.clearTimeout(pending.timer);
          if (asString(msg.message)) {
            pending.reject(new Error(asString(msg.message)));
            return true;
          }
          const files = (Array.isArray(msg.files) ? msg.files : []).flatMap((x): string[] =>
            typeof x === "string" ? [x] : [],
          );
          pending.resolve(files);
        }
        return true;
      }
      default:
        return false;
    }
  }, []);

  return {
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
  };
}
