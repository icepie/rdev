import { availableFileTaskActions } from "../../lib/file-request-state";
import { fmtBytes, statusBadgeClass, type FileTask } from "../../lib/file-task-model";
import { Button } from "../../components/button";
import { Badge } from "../../components/badge";
import { Card } from "../../components/card";
import { Icon } from "../../components/icon";
import { FileIconButton } from "./FileIconButton";

interface FilesTaskDrawerProps {
  open: boolean;
  tasks: FileTask[];
  onClose: () => void;
  onTaskAction: (task: FileTask, act: "pause" | "resume" | "cancel" | "clear") => void;
  t: (k: string) => string;
}

export function FilesTaskDrawer({
  open,
  tasks,
  onClose,
  onTaskAction,
  t,
}: FilesTaskDrawerProps) {
  return (
    <div
      className="file-task-region min-h-0 min-w-0 overflow-hidden"
      inert={!open}
      aria-hidden={!open}
    >
      <Card className="h-full min-h-0 min-w-0 overflow-y-auto rounded-none border-0 border-t border-border-seam bg-sidebar p-2.5 @min-[800px]/files:border-t-0 @min-[800px]/files:border-l">
        <div className="mb-2 flex items-center gap-2">
          <h2 className="flex min-w-0 flex-1 items-center gap-1.5 text-sm font-semibold">
            <Icon name="Files" className="size-4 shrink-0" />
            <span className="truncate">{t("files.tasks")}</span>
            {tasks.length > 0 && (
              <Badge className="border-transparent bg-muted text-xs text-muted-foreground">
                {tasks.length}
              </Badge>
            )}
          </h2>
          <FileIconButton label={t("common.close")} variant="ghost" onClick={onClose}>
            <Icon name="X" className="size-4" />
          </FileIconButton>
        </div>
        <div className="flex flex-col gap-2.5">
          {tasks.length === 0 && (
            <div className="text-sm text-muted-foreground">{t("files.noTasks")}</div>
          )}
          {tasks.map((task) => {
            const actions = availableFileTaskActions(task.status);
            const pct = task.size
              ? Math.min(100, Math.floor(((task.done || 0) * 1000) / task.size) / 10)
              : task.status === "completed"
                ? 100
                : 0;
            const eta =
              task.speed && task.speed > 0 && task.size
                ? Math.max(0, (task.size - (task.done || 0)) / task.speed)
                : 0;
            const stat =
              `${pct}% · ${fmtBytes(task.done || 0)} / ${fmtBytes(task.size || 0)} · ${fmtBytes(task.speed || 0)}/s` +
              (eta ? ` · ${Math.ceil(eta)}s` : "");
            return (
              <div
                key={task.id}
                className="flex flex-col gap-2.5 rounded-lg border border-border p-2.5"
              >
                <div className="min-w-0">
                  <div className="flex min-w-0 items-center gap-2">
                    <Badge className={statusBadgeClass(task.status)}>
                      {t("files.status." + task.status)}
                    </Badge>
                    <strong className="truncate text-sm">{task.name}</strong>
                    <span className="text-muted-foreground">
                      {task.dir === "upload" ? "↑" : "↓"}
                    </span>
                  </div>
                  <div className="mt-1 truncate text-xs text-muted-foreground">
                    {task.device} · {task.path || task.parentPath || ""}
                  </div>
                  <div
                    role="progressbar"
                    aria-label={task.name}
                    aria-valuemin={0}
                    aria-valuemax={100}
                    aria-valuenow={pct}
                    className="mt-2 h-1.5 overflow-hidden rounded-full border border-border bg-muted"
                  >
                    <div
                      className="h-full bg-timeline-accent transition-[width] duration-200"
                      style={{ width: pct + "%" }}
                    />
                  </div>
                  <div className="mt-1.5 break-words text-xs text-muted-foreground">
                    {stat}
                    {task.message ? " · " + task.message : ""}
                  </div>
                  {task.diagnostics && (
                    <div
                      className="text-xs text-muted-foreground"
                      data-testid="file-transfer-diagnostics"
                    >
                      {t(`files.transport.${task.diagnostics.transport}`)}
                      {task.diagnostics.reason
                        ? ` · ${t(`files.rtcReason.${task.diagnostics.reason}`)}`
                        : ""}
                      {task.diagnostics.rttMs !== undefined
                        ? ` · RTT ${Math.round(task.diagnostics.rttMs)}ms`
                        : ""}
                      {task.diagnostics.bufferedBytes !== undefined
                        ? ` · ${t("files.buffered")} ${fmtBytes(task.diagnostics.bufferedBytes)}`
                        : ""}
                      {task.diagnostics.negotiationMs !== undefined
                        ? ` · ${t("files.negotiationTime")} ${Math.round(task.diagnostics.negotiationMs)}ms`
                        : ""}
                    </div>
                  )}
                </div>
                <div className="flex flex-wrap gap-1.5">
                  {(["pause", "resume", "cancel"] as const).map(
                    (action) =>
                      actions[action] && (
                        <Button
                          key={action}
                          variant="outline"
                          size="icon"
                          className="size-8 max-md:pointer-coarse:size-9"
                          aria-label={`${t(`files.${action}`)} ${task.name}`}
                          onClick={() => onTaskAction(task, action)}
                        >
                          <Icon
                            name={
                              action === "pause"
                                ? "Pause"
                                : action === "resume"
                                  ? "Play"
                                  : "X"
                            }
                          />
                        </Button>
                      ),
                  )}
                  {actions.clear && (
                    <FileIconButton
                      label={t("files.clear")}
                      variant="outline"
                      onClick={() => onTaskAction(task, "clear")}
                    >
                      <Icon name="Trash2" className="size-4" />
                    </FileIconButton>
                  )}
                </div>
              </div>
            );
          })}
        </div>
      </Card>
    </div>
  );
}
