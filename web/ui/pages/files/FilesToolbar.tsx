import { type DeviceInfo } from "../../lib/api";
import { isImeComposing } from "../../lib/keyboard";
import { Input } from "../../components/input";
import { Icon } from "../../components/icon";
import { OsIcon } from "../../components/os-icon";
import { deviceOsProps } from "../../components/os-icon-paths";
import { FileIconButton } from "./FileIconButton";

interface FilesToolbarProps {
  device: string;
  deviceInfo: DeviceInfo | undefined;
  pathInput: string;
  onPathInputChange: (value: string) => void;
  onNavigatePath: (path: string) => void;
  onUp: () => void;
  onRefresh: () => void;
  onUploadClick: () => void;
  tasksOpen: boolean;
  taskCount: number;
  onToggleTasks: () => void;
  t: (k: string) => string;
}

export function FilesToolbar({
  device,
  deviceInfo,
  pathInput,
  onPathInputChange,
  onNavigatePath,
  onUp,
  onRefresh,
  onUploadClick,
  tasksOpen,
  taskCount,
  onToggleTasks,
  t,
}: FilesToolbarProps) {
  return (
    <div className="page-toolbar gap-1.5">
      {/* Device is picked from the left rail; keep the toolbar focused on navigation. */}
      <div className="flex h-8 min-w-0 max-w-48 items-center gap-1.5 rounded-md border border-border-seam bg-surface-recessed px-2 text-xs text-muted-foreground select-none">
        <OsIcon {...deviceOsProps(deviceInfo)} className="size-3.5 shrink-0" />
        <span className="truncate">{device || t("terminal.devicePlaceholder")}</span>
      </div>
      <div className="relative min-w-0 flex-1">
        <Icon
          name="Folder"
          className="pointer-events-none absolute left-2 top-1/2 size-3.5 -translate-y-1/2 text-muted-foreground"
        />
        <Input
          spellCheck={false}
          autoComplete="off"
          value={pathInput}
          aria-label={t("files.path")}
          disabled={!device}
          placeholder={t("files.path")}
          className="h-8 min-w-0 border-border-seam bg-surface-recessed pl-7 text-xs"
          onChange={(e) => onPathInputChange(e.target.value)}
          onKeyDown={(e) => {
            if (e.key === "Enter" && !isImeComposing(e.nativeEvent)) {
              onNavigatePath(pathInput.trim());
            }
          }}
        />
      </div>
      <FileIconButton
        label={t("files.up")}
        variant="ghost"
        disabled={!device}
        onClick={onUp}
      >
        <Icon name="ArrowUp" className="size-4" />
      </FileIconButton>
      <FileIconButton
        label={t("files.refresh")}
        variant="ghost"
        disabled={!device}
        onClick={onRefresh}
      >
        <Icon name="Refresh" className="size-4" />
      </FileIconButton>
      <FileIconButton
        label={t("files.upload")}
        variant="secondary"
        disabled={!device}
        onClick={onUploadClick}
      >
        <Icon name="Upload" className="size-4" />
      </FileIconButton>
      <FileIconButton
        label={t("files.tasks")}
        variant={tasksOpen ? "secondary" : "ghost"}
        aria-expanded={tasksOpen}
        onClick={onToggleTasks}
      >
        <span className="relative">
          <Icon name="Files" className="size-4" />
          {taskCount > 0 && (
            <span className="absolute -right-2 -top-2 min-w-3.5 rounded-full bg-foreground px-1 text-center text-2xs font-medium leading-3.5 tabular-nums text-background">
              {taskCount > 99 ? "99+" : taskCount}
            </span>
          )}
        </span>
      </FileIconButton>
    </div>
  );
}
