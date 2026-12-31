import type { Dispatch, MutableRefObject, SetStateAction } from "react";
import type { createFileTreeRPC } from "../../lib/file-tree-rpc";
import type { createTransferAttempts } from "../../lib/file-transfer-attempts";
import type { FileTransferController } from "../../lib/file-transfer-controller";
import type { UploadSource } from "../../lib/file-integrity";
import type { createRemoteFileSources } from "../../lib/file-copy-source";
import type { createFileRTCTransfers } from "../../lib/file-webrtc";
import {
  readListingPage,
  type createListingGuard,
} from "../../lib/file-request-state";
import {
  FILE_LIST_LIMIT,
  type FileEntry,
  type FileTask,
  type ListView,
} from "../../lib/file-task-model";
import { forgetDevicePassword, rememberDevicePassword } from "../../lib/api";

export interface ListWaiter {
  path: string;
  device: string;
  entries: FileEntry[];
  resolve: (entries: FileEntry[]) => void;
  reject: (e: Error) => void;
}

export interface FilesMessageContext {
  copySources: MutableRefObject<ReturnType<typeof createRemoteFileSources>>;
  fileRTC: MutableRefObject<ReturnType<typeof createFileRTCTransfers>>;
  treeRPC: MutableRefObject<ReturnType<typeof createFileTreeRPC> | null>;
  authWaitersRef: MutableRefObject<
    Map<string, { resolve: (ok: boolean) => void; pw: string; timer: number }>
  >;
  directoryWaiters: MutableRefObject<
    Map<string, { resolve(): void; reject(error: Error): void }>
  >;
  listWaitersRef: MutableRefObject<Map<string, ListWaiter>>;
  listingGuard: MutableRefObject<ReturnType<typeof createListingGuard>>;
  currentPathRef: MutableRefObject<string>;
  directoryReadyRef: MutableRefObject<boolean>;
  parentPathRef: MutableRefObject<string>;
  listOffsetRef: MutableRefObject<number>;
  listTotalRef: MutableRefObject<number>;
  listTruncatedRef: MutableRefObject<boolean>;
  tasksRef: MutableRefObject<Map<string, FileTask> | null>;
  transferAttempts: MutableRefObject<ReturnType<typeof createTransferAttempts>>;
  filesByTaskRef: MutableRefObject<Map<string, UploadSource & { name: string }>>;
  transfer: FileTransferController;
  acceptPreview: (msg: Record<string, unknown>) => boolean;
  send: (msg: Record<string, unknown>) => void;
  saveTasks: () => void;
  bump: () => void;
  setAlertMsg: Dispatch<SetStateAction<string>>;
  setEntries: Dispatch<SetStateAction<FileEntry[]>>;
  setPathInput: Dispatch<SetStateAction<string>>;
  setTreeRevision: Dispatch<SetStateAction<number>>;
  setListView: Dispatch<SetStateAction<ListView>>;
  t: () => (k: string, v?: Record<string, string | number>) => string;
}

export function handleFilesTextMessage(
  msg: Record<string, unknown>,
  ctx: FilesMessageContext,
): void {
  if (ctx.copySources.current.text(msg)) return;
  if (ctx.fileRTC.current.text(msg)) return;
  if (ctx.treeRPC.current?.accept(msg)) return;

  if (msg.op === "auth_ok" || msg.op === "auth_fail" || msg.op === "auth_required") {
    const id = typeof msg.deviceId === "string" ? msg.deviceId : "";
    const waiters = ctx.authWaitersRef.current;
    const keys = id ? [id] : [...waiters.keys()];
    const ok = msg.op === "auth_ok";
    for (const key of keys) {
      const w = waiters.get(key);
      if (!w) continue;
      clearTimeout(w.timer);
      waiters.delete(key);
      if (ok) rememberDevicePassword(key, w.pw);
      else forgetDevicePassword(key);
      w.resolve(ok);
    }
    if (!ok) {
      if (id && !waiters.has(id)) forgetDevicePassword(id);
      ctx.setAlertMsg(
        typeof msg.message === "string" && msg.message
          ? msg.message
          : ctx.t()("common.passwordWrong"),
      );
    }
    if (msg.op !== "auth_required" || (!msg.taskId && !msg.requestId)) return;
    msg = { ...msg, op: "error" };
  }

  if (ctx.acceptPreview(msg)) return;
  if (msg.op === "file_content") return;

  const directoryRequest =
    typeof msg.requestId === "string"
      ? ctx.directoryWaiters.current.get(msg.requestId)
      : undefined;
  if (directoryRequest && (msg.op === "mkdir_result" || msg.op === "error")) {
    ctx.directoryWaiters.current.delete(String(msg.requestId));
    if (msg.op === "mkdir_result" && msg.success === true) directoryRequest.resolve();
    else {
      directoryRequest.reject(
        new Error(String(msg.error || msg.message || ctx.t()("common.error"))),
      );
    }
    return;
  }

  if (msg.op === "error" && msg.requestId) {
    msg = {
      ...msg,
      op: "list_result",
      error: msg.message || msg.error || ctx.t()("common.error"),
    };
  }

  if (msg.op === "list_result") {
    const rid = typeof msg.requestId === "string" ? msg.requestId : "";
    const waiter = rid ? ctx.listWaitersRef.current.get(rid) : undefined;
    if (waiter) {
      if (msg.error) {
        ctx.listWaitersRef.current.delete(rid);
        waiter.reject(new Error(String(msg.error)));
        return;
      }
      const page = (Array.isArray(msg.entries) ? msg.entries : []) as FileEntry[];
      const pagination = readListingPage(msg, waiter.entries.length, page.length);
      if (!pagination) {
        ctx.listWaitersRef.current.delete(rid);
        waiter.reject(new Error(ctx.t()("files.paginationFailed")));
        return;
      }
      waiter.entries = waiter.entries.concat(page);
      if (pagination.more) {
        ctx.send({
          op: "list",
          deviceId: waiter.device,
          requestId: rid,
          path: waiter.path,
          offset: waiter.entries.length,
          limit: FILE_LIST_LIMIT,
        });
      } else {
        ctx.listWaitersRef.current.delete(rid);
        waiter.resolve(waiter.entries);
      }
      return;
    }

    if (!ctx.listingGuard.current.consume(rid)) return;
    if (msg.error) {
      if (ctx.listingGuard.current.offset() > 0) {
        ctx.setAlertMsg(String(msg.error));
        return;
      }
      ctx.listOffsetRef.current = 0;
      ctx.listTotalRef.current = 0;
      ctx.listTruncatedRef.current = false;
      ctx.setEntries([]);
      ctx.setListView({ notice: String(msg.error), truncated: false, shown: 0, total: 0 });
      return;
    }

    const resultPath =
      typeof msg.path === "string" && msg.path ? msg.path : ctx.currentPathRef.current;
    const offset = Number(msg.offset || 0);
    const newEntries = (Array.isArray(msg.entries) ? msg.entries : []) as FileEntry[];
    const pagination = readListingPage(
      msg,
      ctx.listingGuard.current.offset(),
      newEntries.length,
    );
    if (!pagination) {
      ctx.listTruncatedRef.current = false;
      ctx.setListView((previous) => ({
        ...previous,
        truncated: false,
        notice: ctx.t()("files.paginationFailed"),
      }));
      return;
    }
    const append = offset > 0 && resultPath === ctx.currentPathRef.current;
    ctx.currentPathRef.current = resultPath;
    ctx.directoryReadyRef.current = !!resultPath;
    ctx.parentPathRef.current =
      typeof msg.parent === "string" && msg.parent ? msg.parent : resultPath;
    ctx.setPathInput(resultPath);
    ctx.setEntries((prev) => (append ? prev.concat(newEntries) : newEntries));
    if (!append) ctx.setTreeRevision((value) => value + 1);
    ctx.listOffsetRef.current = pagination.nextOffset;
    ctx.listTotalRef.current = pagination.total;
    ctx.listTruncatedRef.current = pagination.more;
    ctx.setListView({
      truncated: ctx.listTruncatedRef.current,
      shown: append ? ctx.listOffsetRef.current : newEntries.length,
      total: ctx.listTotalRef.current,
    });
    return;
  }

  if (ctx.transfer.onTaskMessage(msg)) {
    ctx.bump();
    return;
  }

  const taskId = typeof msg.taskId === "string" ? msg.taskId : "";
  const task = ctx.tasksRef.current!.get(ctx.transferAttempts.current.resolve(taskId) || "");
  if (msg.op === "canceled" && task) {
    if (task.status === "completed" || task.status === "failed" || task.status === "saving") {
      return;
    }
    ctx.transfer.stopUpload(task);
    if (task.status !== "paused") {
      task.status = "canceled";
      task.blobParts = undefined;
      ctx.filesByTaskRef.current.delete(task.id);
    }
    ctx.saveTasks();
  }
  ctx.bump();
}
