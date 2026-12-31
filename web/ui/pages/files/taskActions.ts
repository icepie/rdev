import type { MutableRefObject, RefObject } from "react";
import type { createTransferAttempts } from "../../lib/file-transfer-attempts";
import type { FileTransferController } from "../../lib/file-transfer-controller";
import type { UploadSource } from "../../lib/file-integrity";
import type { createFileRTCTransfers } from "../../lib/file-webrtc";
import type { createDiskDownloads } from "../../lib/file-download-disk";
import { availableFileTaskActions } from "../../lib/file-request-state";
import type { FileTask } from "../../lib/file-task-model";

export interface FileTaskActionContext {
  tasksRef: MutableRefObject<Map<string, FileTask> | null>;
  transferAttempts: MutableRefObject<ReturnType<typeof createTransferAttempts>>;
  fileRTC: MutableRefObject<ReturnType<typeof createFileRTCTransfers>>;
  diskDownloads: MutableRefObject<ReturnType<typeof createDiskDownloads>>;
  filesByTaskRef: MutableRefObject<Map<string, UploadSource & { name: string }>>;
  reselectTaskRef: MutableRefObject<string | null>;
  fileInputRef: RefObject<HTMLInputElement | null>;
  transfer: FileTransferController;
  send: (msg: Record<string, unknown>) => void;
  saveTasks: () => void;
  bump: () => void;
  t: () => (k: string) => string;
}

export function runFileTaskAction(
  task: FileTask,
  act: "pause" | "resume" | "cancel" | "clear",
  ctx: FileTaskActionContext,
): void {
  if (ctx.tasksRef.current!.get(task.id) !== task || !availableFileTaskActions(task.status)[act]) {
    return;
  }
  if (act !== "resume") {
    ctx.fileRTC.current.close(ctx.transferAttempts.current.current(task.id), false);
  }
  if (act === "cancel" || act === "clear") ctx.diskDownloads.current.abort(task.id);
  if (act === "pause") {
    ctx.diskDownloads.current.get(task.id)?.suspend();
    ctx.transfer.stopUpload(task);
    task.status = "paused";
    ctx.send({
      op: "cancel",
      taskId: ctx.transferAttempts.current.current(task.id),
      offset: task.done || 0,
    });
  }
  if (act === "resume") {
    task.status = "running";
    task.message = "";
    if (task.dir === "upload") {
      const file = ctx.filesByTaskRef.current.get(task.id);
      if (!file) {
        ctx.reselectTaskRef.current = task.id;
        ctx.fileInputRef.current?.click();
        task.status = "failed";
        task.message = ctx.t()("files.reselect");
      } else {
        ctx.transfer.startTransfer(task, {
          op: "upload_start",
          deviceId: task.device,
          parentPath: task.parentPath,
          name: task.name,
          size: task.size,
        });
      }
    } else {
      task.blobParts = task.blobParts || [];
      ctx.transfer.resumeDownload(task, task.done || 0, ctx.t()("files.resuming"));
    }
  }
  if (act === "cancel") {
    ctx.transfer.stopUpload(task);
    task.status = "canceled";
    task.blobParts = undefined;
    ctx.filesByTaskRef.current.delete(task.id);
    ctx.send({
      op: "cancel",
      taskId: ctx.transferAttempts.current.current(task.id),
      offset: task.done || 0,
    });
  }
  if (act === "clear") {
    ctx.transfer.stopUpload(task);
    ctx.transferAttempts.current.remove(task.id);
    ctx.tasksRef.current!.delete(task.id);
    ctx.filesByTaskRef.current.delete(task.id);
  }
  ctx.saveTasks();
  ctx.bump();
}
