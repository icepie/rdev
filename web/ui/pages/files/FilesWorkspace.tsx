import { type DragEvent } from "react";
import { FileWorkspaceDivider } from "../../components/file-workspace-divider";
import { FileEditorTabs } from "../../components/file-editor-tabs";
import { FileExplorer } from "../../components/file-explorer";
import type { TreeEntry } from "../../lib/file-tree-rpc";
import type { PreviewTab } from "../../lib/file-preview-tabs";
import type { FileEntry, FileTask, ListView } from "../../lib/file-task-model";
import { cn } from "../../lib/utils";
import { Button } from "../../components/button";
import { Icon } from "../../components/icon";
import { FILE_DRAG_MIME, type FilesPaneApi, type PaneDragItem } from "./types";
import { FileIconButton } from "./FileIconButton";
import { FilesTableView } from "./FilesTableView";
import { FilesTaskDrawer } from "./FilesTaskDrawer";

interface FilesWorkspaceProps {
  device: string;
  leafId: number;
  currentPath: string;
  entries: FileEntry[];
  listView: ListView;
  showInfoRow: boolean;
  details: boolean;
  showEditor: boolean;
  dragging: boolean;
  tasksOpen: boolean;
  sortedTasks: FileTask[];
  treeRevision: number;
  fileOperations: string[];
  connected: boolean;
  tabs: PreviewTab[];
  activeTab: string;
  panesRef: { current: Map<number, FilesPaneApi> };
  onSetDetails: (details: boolean) => void;
  onSetShowEditor: (show: boolean) => void;
  onSetDragging: (dragging: boolean) => void;
  onPaneDragOver: (e: DragEvent) => void;
  onDrop: (e: DragEvent) => void;
  onNavigate: (path: string) => void;
  onLoadMore: () => void;
  onOpenPreview: (path: string, refresh?: boolean) => void;
  onDownloadEntry: (entry: { path: string; name: string; size?: number }) => void;
  onDownloadTab: (tab: PreviewTab) => void;
  onTreeOperation: (
    op: "mkdir" | "rename" | "delete" | "newFile",
    entry: TreeEntry,
    name: string,
  ) => Promise<void>;
  onLoadTreeDirectory: (path: string) => Promise<FileEntry[]>;
  onTransferItems: (targetLeaf: number, items: PaneDragItem[]) => void;
  onSelectTab: (key: string) => void;
  onCloseTab: (key: string) => void;
  onCloseTasks: () => void;
  onTaskAction: (task: FileTask, act: "pause" | "resume" | "cancel" | "clear") => void;
  t: (k: string, vars?: Record<string, string | number>) => string;
}

export function FilesWorkspace({
  device,
  leafId,
  currentPath,
  entries,
  listView,
  showInfoRow,
  details,
  showEditor,
  dragging,
  tasksOpen,
  sortedTasks,
  treeRevision,
  fileOperations,
  connected,
  tabs,
  activeTab,
  panesRef,
  onSetDetails,
  onSetShowEditor,
  onSetDragging,
  onPaneDragOver,
  onDrop,
  onNavigate,
  onLoadMore,
  onOpenPreview,
  onDownloadEntry,
  onDownloadTab,
  onTreeOperation,
  onLoadTreeDirectory,
  onTransferItems,
  onSelectTab,
  onCloseTab,
  onCloseTasks,
  onTaskAction,
  t,
}: FilesWorkspaceProps) {
  return (
    <div className="file-workspace-grid min-h-0 flex-1 overflow-hidden" data-tasks-open={tasksOpen}>
      <div
        className="file-editor-workspace"
        data-details={details}
        data-editor-open={showEditor && tabs.length > 0}
      >
        <div
          className={cn(
            "file-explorer-region relative min-h-0 min-w-0 overflow-hidden border-r border-border-seam",
            dragging && "ring-1 ring-inset ring-timeline-accent",
          )}
          onDragOver={(e) => {
            onPaneDragOver(e);
            if (
              e.dataTransfer.types.includes("Files") ||
              e.dataTransfer.types.includes(FILE_DRAG_MIME)
            ) {
              e.preventDefault();
              onSetDragging(true);
            }
          }}
          onDragLeave={(e) => {
            if (!e.relatedTarget || !e.currentTarget.contains(e.relatedTarget as Node)) {
              onSetDragging(false);
            }
          }}
          onDrop={(e) => {
            onSetDragging(false);
            onDrop(e);
          }}
        >
          {dragging && (
            <div className="pointer-events-none absolute inset-2 z-20 flex flex-col items-center justify-center gap-2 rounded-lg border border-dashed border-timeline-accent bg-background/90 text-sm text-timeline-accent shadow-lg">
              <Icon name="Upload" className="size-6" />
              <span>{t("files.dropHint")}</span>
            </div>
          )}
          <div className="flex min-h-9 shrink-0 items-center gap-2 border-b border-border-seam bg-surface-raised px-2">
            <div className="flex min-w-0 flex-1 items-center gap-1.5 text-xs text-muted-foreground">
              <Icon name="Folder" className="size-3.5 shrink-0 text-file-accent" />
              <span className="truncate font-mono">{currentPath || "/"}</span>
            </div>
            <div className="flex shrink-0 items-center gap-0.5">
              <FileIconButton
                label={t("files.explorer")}
                variant={!details ? "secondary" : "ghost"}
                aria-pressed={!details}
                onClick={() => onSetDetails(false)}
              >
                <Icon name="Folder" className="size-4" />
              </FileIconButton>
              <FileIconButton
                label={t("files.listView")}
                variant={details ? "secondary" : "ghost"}
                aria-pressed={details}
                onClick={() => onSetDetails(true)}
              >
                <Icon name="Files" className="size-4" />
              </FileIconButton>
              {tabs.length > 0 && (
                <FileIconButton
                  label={t("files.openFiles")}
                  variant={showEditor ? "secondary" : "ghost"}
                  onClick={() => onSetShowEditor(true)}
                >
                  <Icon name="File" className="size-4" />
                </FileIconButton>
              )}
            </div>
          </div>
          {details ? (
            <FilesTableView
              device={device}
              entries={entries}
              listView={listView}
              showInfoRow={showInfoRow}
              leafId={leafId}
              panesRef={panesRef}
              onNavigate={onNavigate}
              onLoadMore={onLoadMore}
              onOpenPreview={(path) => onOpenPreview(path)}
              onDownload={onDownloadEntry}
              onTransferItems={onTransferItems}
              t={t}
            />
          ) : (
            <FileExplorer
              operations={fileOperations}
              key={JSON.stringify([device, currentPath])}
              refreshKey={treeRevision}
              path={currentPath}
              entries={entries}
              stateKey={JSON.stringify([device, leafId])}
              onDownload={onDownloadEntry}
              onOperation={onTreeOperation}
              loading={listView.notice === t("common.connecting")}
              notice={listView.notice}
              selected={tabs.find((tab) => tab.key === activeTab)?.path}
              onDragStart={(entry, event) => {
                event.dataTransfer.setData(
                  FILE_DRAG_MIME,
                  JSON.stringify({
                    src: leafId,
                    items: [{ ...entry, size: entry.size || 0 }],
                  }),
                );
                event.dataTransfer.effectAllowed = "copy";
              }}
              load={onLoadTreeDirectory}
              onOpen={(path) => onOpenPreview(path)}
              onNavigate={onNavigate}
              t={t}
            />
          )}
          {listView.truncated && !details && (
            <Button variant="ghost" size="sm" onClick={onLoadMore}>
              {t("files.loadMore")}
            </Button>
          )}
        </div>
        <FileWorkspaceDivider
          storageKey={JSON.stringify(["file-split", device, leafId])}
          label={t("files.resizeExplorer")}
        />
        <div className="file-editor-region min-h-0 min-w-0 overflow-hidden">
          <Button
            className="file-explorer-back shrink-0"
            variant="ghost"
            size="sm"
            onClick={() => onSetShowEditor(false)}
          >
            <Icon name="ChevronLeft" />
            {t("files.explorer")}
          </Button>
          <div className="min-h-0 flex-1">
            <FileEditorTabs
              tabs={tabs}
              active={activeTab}
              onSelect={onSelectTab}
              onClose={onCloseTab}
              onRefresh={(path) => onOpenPreview(path, true)}
              connected={connected}
              onDownload={onDownloadTab}
              t={t}
            />
          </div>
        </div>
      </div>

      <FilesTaskDrawer
        open={tasksOpen}
        tasks={sortedTasks}
        onClose={onCloseTasks}
        onTaskAction={onTaskAction}
        t={t}
      />
    </div>
  );
}
