import { fmtBytes, type FileEntry, type ListView } from "../../lib/file-task-model";
import { cn } from "../../lib/utils";
import { Button } from "../../components/button";
import { Card } from "../../components/card";
import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuTrigger,
} from "../../components/dropdown-menu";
import {
  Table,
  TableBody,
  TableCell,
  TableHead,
  TableHeader,
  TableRow,
} from "../../components/table";
import { Icon } from "../../components/icon";
import { FileIconButton } from "./FileIconButton";
import { FILE_DRAG_MIME, type FilesPaneApi, type PaneDragItem } from "./types";

interface FilesTableViewProps {
  device: string;
  entries: FileEntry[];
  listView: ListView;
  showInfoRow: boolean;
  leafId: number;
  panesRef: { current: Map<number, FilesPaneApi> };
  onNavigate: (path: string) => void;
  onLoadMore: () => void;
  onOpenPreview: (path: string) => void;
  onDownload: (entry: FileEntry) => void;
  onTransferItems: (targetLeaf: number, items: PaneDragItem[]) => void;
  t: (k: string, vars?: Record<string, string | number>) => string;
}

export function FilesTableView({
  device,
  entries,
  listView,
  showInfoRow,
  leafId,
  panesRef,
  onNavigate,
  onLoadMore,
  onOpenPreview,
  onDownload,
  onTransferItems,
  t,
}: FilesTableViewProps) {
  return (
    <Card className="min-h-0 min-w-0 flex-1 overflow-auto rounded-none border-0 [&>div]:h-full">
      <Table className="table-fixed">
        <TableHeader className="sticky top-0 z-10 bg-background">
          <TableRow>
            <TableHead>{t("files.name")}</TableHead>
            <TableHead className="w-20 whitespace-nowrap">{t("files.size")}</TableHead>
            <TableHead className="hidden w-48 @min-[800px]/files:table-cell">
              {t("files.modified")}
            </TableHead>
            <TableHead className="w-20">
              <span className="sr-only">{t("files.actions")}</span>
            </TableHead>
          </TableRow>
        </TableHeader>
        <TableBody>
          {listView.notice ? (
            <TableRow>
              <TableCell colSpan={4} className="py-12 text-center text-muted-foreground" role="status">
                {listView.notice}
              </TableCell>
            </TableRow>
          ) : (
            <>
              {showInfoRow && (
                <TableRow className="bg-timeline-accent/5 hover:bg-timeline-accent/5">
                  <TableCell colSpan={4} className="text-muted-foreground">
                    {t("files.showing", {
                      shown: listView.shown || entries.length,
                      total: listView.total || entries.length,
                    })}
                    {listView.truncated && (
                      <Button
                        variant="outline"
                        size="sm"
                        className="ml-2.5"
                        onClick={onLoadMore}
                      >
                        {t("files.loadMore")}
                      </Button>
                    )}
                  </TableCell>
                </TableRow>
              )}
              {entries.length === 0 ? (
                <TableRow>
                  <TableCell colSpan={4} className="py-12 text-center text-muted-foreground">
                    {device ? t("files.emptyDir") : t("files.empty")}
                  </TableCell>
                </TableRow>
              ) : (
                entries.map((entry) => (
                  <TableRow
                    key={entry.path}
                    draggable
                    onDragStart={(e) => {
                      e.dataTransfer.setData(
                        FILE_DRAG_MIME,
                        JSON.stringify({
                          src: leafId,
                          items: [
                            {
                              name: entry.name,
                              isDir: entry.isDir,
                              size: entry.size,
                              path: entry.path,
                            },
                          ],
                        }),
                      );
                      e.dataTransfer.effectAllowed = "copy";
                    }}
                  >
                    <TableCell>
                      <button
                        type="button"
                        className={cn(
                          "inline-flex max-w-full min-w-0 cursor-pointer items-center gap-1.5 rounded-sm text-sm text-foreground hover:text-timeline-accent focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring",
                        )}
                        title={entry.name}
                        onClick={() => {
                          if (entry.isDir) onNavigate(entry.path);
                          else onOpenPreview(entry.path);
                        }}
                      >
                        <Icon
                          name={entry.isDir ? "Folder" : "File"}
                          className="size-4 shrink-0"
                        />
                        <span className="truncate">{entry.name}</span>
                      </button>
                    </TableCell>
                    <TableCell className="whitespace-nowrap tabular-nums">
                      {entry.isDir ? "--" : fmtBytes(entry.size)}
                    </TableCell>
                    <TableCell className="hidden text-muted-foreground @min-[800px]/files:table-cell">
                      {entry.modTime ? new Date(entry.modTime).toLocaleString() : ""}
                    </TableCell>
                    <TableCell>
                      <div className="flex items-center justify-end gap-0.5">
                        {!entry.isDir && (
                          <FileIconButton
                            label={t("files.download")}
                            variant="ghost"
                            onClick={() => onDownload(entry)}
                          >
                            <Icon name="Download" className="size-4" />
                          </FileIconButton>
                        )}
                        {/* Cross-pane transfer menu (split view). */}
                        <DropdownMenu>
                          <DropdownMenuTrigger asChild>
                            <Button
                              type="button"
                              variant="ghost"
                              size="icon"
                              className="size-8 max-md:pointer-coarse:size-9"
                              aria-label={t("files.transfer")}
                            >
                              <Icon name="MoreHorizontal" className="size-4" />
                            </Button>
                          </DropdownMenuTrigger>
                          <DropdownMenuContent align="end">
                            {[...panesRef.current.entries()].filter(
                              ([id]) => id !== leafId,
                            ).length === 0 && (
                              <DropdownMenuItem disabled>
                                {t("files.noOtherPane")}
                              </DropdownMenuItem>
                            )}
                            {[...panesRef.current.entries()]
                              .filter(([id]) => id !== leafId)
                              .map(([id, api]) => (
                                <DropdownMenuItem
                                  key={id}
                                  disabled={!api.deviceId()}
                                  onSelect={() =>
                                    onTransferItems(id, [
                                      {
                                        name: entry.name,
                                        isDir: entry.isDir,
                                        size: entry.size,
                                        path: entry.path,
                                      },
                                    ])
                                  }
                                >
                                  <Icon name="ArrowRight" className="size-4 shrink-0" />
                                  <span className="min-w-0 truncate">
                                    {t("files.transferTo", {
                                      device: api.deviceId() || "…",
                                    })}
                                  </span>
                                </DropdownMenuItem>
                              ))}
                          </DropdownMenuContent>
                        </DropdownMenu>
                      </div>
                    </TableCell>
                  </TableRow>
                ))
              )}
            </>
          )}
        </TableBody>
      </Table>
    </Card>
  );
}
