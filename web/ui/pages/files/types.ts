import { type UploadSource } from "../../lib/file-integrity";

/* Shared transfer-task storage key */
export const TASKS_KEY = "rdevFileTasks";

/* Drag payload + inter-pane API for moving files between split panes. */
export const FILE_DRAG_MIME = "application/x-rdev-pane-file";

export interface PaneDragItem {
  name: string;
  isDir: boolean;
  size: number;
  path: string;
}

export interface FilesPaneApi {
  deviceId(): string;
  currentPath(): string;
  directoryReady(): boolean;
  transferItemsTo(targetLeaf: number, items: PaneDragItem[]): Promise<void>;
  createDirectory(path: string, device: string): Promise<void>;
  receiveUpload(
    file: UploadSource & { name: string },
    parentDir: string,
    device: string,
  ): void;
}
