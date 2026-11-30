import { CommandOutputBody } from "./command-output";
import { Icon } from "../icon";
import { CanvasPreview } from "./canvas-preview";
import { ImagePreview } from "./image-preview";
import { DisclosureBody } from "../disclosure-body";
import { SyntaxCode } from "../syntax-code";
import { Fragment, useState } from "react";
import { Link } from "react-router-dom";
import { cn } from "../../lib/utils";
import { apiJSON } from "../../lib/api";
import { Button } from "../button";
import { PierreFileDiff } from "./diff-view";
import { ToolIcon } from "./tool-icon";
import {
  PAST_ROW_DIM_CLASS,
  bundleSegment,
  diffStatsOf,
  formatDuration,
  imageMimeOf,
  rowTarget,
  rowVerb,
  toolDurationMs,
  toolImageDataUrl,
  workKindOf,
  type ToolBundle,
} from "./transcript-rows";
import type { ToolItem, Translator } from "./types";

/* bb per-kind work row: file paths open the shared right-panel preview;
 * file-change bodies still render their inline diff for quick inspection. */

interface RowProps {
  tool: ToolItem;
  t: Translator;
  dimmed?: boolean;
  onOpenFile?: (path: string) => void;
}

function parseArgs(args: string): Record<string, unknown> | null {
  try {
    const parsed: unknown = JSON.parse(args);
    if (parsed && typeof parsed === "object" && !Array.isArray(parsed))
      return parsed as Record<string, unknown>;
  } catch {
    /* keep null */
  }
  return null;
}

/* bb thread→panel linkage: the path arg a row can hand to the side panel. */
function pathArgOf(tool: ToolItem): string | null {
  const path = parseArgs(tool.args)?.path;
  return typeof path === "string" && path ? path : null;
}

/* bb ToolCallDetailBlock: strings raw, structured arguments indented. */
function formatArgValue(value: unknown): string {
  if (typeof value === "string") return value;
  if (value === null) return "null";
  if (typeof value === "number" || typeof value === "boolean")
    return String(value);
  return JSON.stringify(value, null, 2) ?? "undefined";
}

/* Standard result card shared by non-command bodies. The server already
 * bounds stored output; keep its retained tail and truncation marker intact. */
function ResultCard({ tool, embedded = false }: { tool: ToolItem; t: Translator; embedded?: boolean }) {
  const result = tool.result;
  return (
    <div
      className={cn(
        !embedded && "overflow-hidden rounded-lg border bg-card",
        !embedded && (tool.isError ? "border-destructive" : "border-border"),
      )}
    >
      <div className={cn("max-h-72 overflow-auto font-mono text-xs leading-tight whitespace-pre text-foreground select-text", !embedded && "px-4 py-3")}>
        <SyntaxCode code={result || "…"} language={tool.name === "read_file" ? pathArgOf(tool)?.split(".").pop() ?? "text" : /^[\s]*[\[{]/.test(result) ? "json" : "text"} />
      </div>
    </div>
  );
}

/* bb ToolCallDetailBlock CollapsibleHeader: `key: value` lines clamped to
 * 3 lines with a gradient fade and a Show more/less toggle. */
function ArgsBlock({
  tool,
  t,
}: {
  tool: ToolItem;
  t: Translator;
}) {
  const [expanded, setExpanded] = useState(false);
  const parsed = parseArgs(tool.args);
  const entries: [string, string][] = parsed
    ? Object.entries(parsed).map(([k, v]) => [k, formatArgValue(v)])
    : tool.args.trim()
      ? [["args", tool.args]]
      : [];
  if (entries.length === 0) return null;
  const joined = [tool.name, ...entries.map(([k, v]) => `${k}: ${v}`)].join("\n");
  const collapsible = joined.split("\n").length > 3 || joined.length > 240;
  return (
    <div className="font-mono text-xs leading-tight text-foreground select-text">
        <div className="relative">
          <div
            className={cn(
              "whitespace-pre-wrap break-words",
              collapsible && !expanded && "line-clamp-3",
            )}
          >
            <span className="font-semibold">{tool.name}</span>
            {entries.map(([key, value]) => (
              <Fragment key={key}>
                {"\n"}
                <span className="text-muted-foreground">{key}: </span>
                <span>{value}</span>
              </Fragment>
            ))}
          </div>
          {collapsible && !expanded && (
            <div className="absolute inset-x-0 bottom-0 flex items-end justify-end bg-gradient-to-t from-card from-30% to-transparent pt-3">
              <button
                type="button"
                onClick={() => setExpanded(true)}
                aria-expanded={false}
                className="text-2xs text-timeline-accent hover:underline"
              >
                {t("agent.showMore")}
              </button>
            </div>
          )}
        </div>
        {collapsible && expanded && (
          <div className="mt-1 flex justify-end">
            <button
              type="button"
              onClick={() => setExpanded(false)}
              aria-expanded={true}
              className="text-2xs text-timeline-accent hover:underline"
            >
              {t("agent.showLess")}
            </button>
          </div>
        )}
    </div>
  );
}

/* bb QuestionWorkRowBody (settled): the prompt in subtle text, the answer
 * in foreground, "No answer" when dismissed. Live asks use the interactive
 * AskItem card instead — this body only appears for settled/history rows. */
function QuestionRowBody({
  tool,
  t,
}: {
  tool: ToolItem;
  t: Translator;
}) {
  let question = tool.summary;
  try {
    const parsed: unknown = JSON.parse(tool.args);
    if (parsed && typeof parsed === "object" && !Array.isArray(parsed)) {
      const q = (parsed as Record<string, unknown>).question;
      if (typeof q === "string" && q) question = q;
    }
  } catch {
    /* keep summary */
  }
  const answer = tool.result.trim();
  const dismissed = answer.startsWith("[question dismissed");
  return (
    <div className="rounded-lg border border-border bg-card px-4 py-3 text-xs leading-snug">
      <div className="text-subtle-foreground whitespace-pre-wrap break-words">
        {question}
      </div>
      <div
        className={cn(
          "mt-0.5 whitespace-pre-wrap break-words",
          dismissed ? "text-subtle-foreground" : "text-foreground",
        )}
      >
        {dismissed || !answer ? t("agent.rowNoAnswer") : answer}
      </div>
    </div>
  );
}

type ScheduleCardData = { id: string; name?: string; state?: string; kind?: string; link?: string };

function scheduleCardData(result: string): ScheduleCardData | null {
  let value: unknown;
  try { value = JSON.parse(result); } catch { return null; }
  if (!value || typeof value !== "object" || Array.isArray(value)) return null;
  const candidate = "data" in value && value.data && typeof value.data === "object" ? value.data : value;
  if (!candidate || typeof candidate !== "object" || !("id" in candidate) || typeof candidate.id !== "string") return null;
  const id = candidate.id;
  const state = "state" in candidate && typeof candidate.state === "string" ? candidate.state : undefined;
  const kind = "kind" in candidate && typeof candidate.kind === "string" ? candidate.kind : undefined;
  const name = "name" in candidate && typeof candidate.name === "string" ? candidate.name : undefined;
  const link = "link" in candidate && typeof candidate.link === "string" ? candidate.link : `/tasks/${encodeURIComponent(id)}`;
  if (!state && !kind && !name && !link.includes("/tasks/")) return null;
  return { id, state, kind, name, link };
}

function ScheduleResultCard({ data, t }: { data: ScheduleCardData; t: Translator }) {
  const [state, setState] = useState(data.state || "");
  const [busy, setBusy] = useState(false);
  const togglePause = async () => {
    if (busy) return;
    setBusy(true);
    try {
      const action = state === "paused" ? "enable" : "pause";
      const response = await apiJSON<{ data?: { state?: string }; error?: string }>("/api/schedules", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ action, id: data.id }) });
      if (response.error) throw new Error(response.error);
      setState(response.data?.state || (action === "pause" ? "paused" : "enabled"));
    } finally { setBusy(false); }
  };
  return <div className="mt-2 flex flex-wrap items-center gap-2 rounded-lg border border-border bg-card px-3 py-2 text-xs"><span className="font-medium">{data.name || data.id}</span>{data.kind && <span className="text-muted-foreground">{data.kind}</span>}{state && <span className="rounded bg-secondary px-1.5 py-0.5">{state}</span>}<Link className="text-timeline-accent hover:underline" to={data.link || `/tasks/${encodeURIComponent(data.id)}`}>{t("tasks.openSchedule")}</Link>{state && state !== "completed" && <Button size="sm" variant="ghost" disabled={busy} onClick={() => void togglePause()}>{state === "paused" ? t("tasks.enable") : t("tasks.pause")}</Button>}</div>;
}

function ToolRowBody({
  tool,
  t,
  onOpenFile,
}: {
  tool: ToolItem;
  t: Translator;
  onOpenFile?: (path: string) => void;
}) {
  const kind = workKindOf(tool.name);
  const result = tool.result.trim();
  const schedule = scheduleCardData(result);
  if (schedule) return <ScheduleResultCard data={schedule} t={t} />;
  if (tool.name === "canvas") return <CanvasPreview tool={tool} t={t} />;
  if (kind === "command") return <CommandOutputBody tool={tool} t={t} />;
  if (kind === "question") return <QuestionRowBody tool={tool} t={t} />;
  /* Image read: the base64 tool result renders as an <img> (click opens the
   * full preview tab) instead of the raw blob. */
  const imageUrl = toolImageDataUrl(tool);
  if (imageUrl) {
    return <ImagePreview src={imageUrl} name={rowTarget(tool)} />;
  }

  if (kind === "file-read" && imageMimeOf(pathArgOf(tool) || "") &&
      /^(\[image preview\]|\[binary file,)/.test(result)) {
    return <button type="button" disabled={!onOpenFile} onClick={() => onOpenFile?.(pathArgOf(tool) || rowTarget(tool))}
      className="rounded-md border border-border p-3 text-left text-xs text-muted-foreground hover:bg-state-hover disabled:cursor-default">
      {t("agent.imagePreviewReload")}
    </button>;
  }
  if (kind === "file-change") {
    /* bb TimelineFileDiffBlock; write_file without a diff falls back to the
     * plain result card. Result card repeats only when it adds information
     * beyond the patch itself. */
    if (!tool.diff) return <ResultCard tool={tool} t={t} />;
    const redundant = !result || result === tool.diff.trim();
    return (
      <>
        <div className="max-h-80 overflow-auto rounded-lg border border-border bg-background">
          <PierreFileDiff patch={tool.diff} view="unified" overflow="wrap" />
        </div>
        {!redundant && <ResultCard tool={tool} t={t} />}
      </>
    );
  }
  /* file-read / search / todo / generic (bb ToolCallDetailBlock). */
  const skipResult =
    kind === "todo" && (result === "" || result === "{}");
  return (
    <div className={cn("overflow-hidden rounded-lg border bg-card px-4 py-3", tool.isError ? "border-destructive" : "border-border")}>
      <ArgsBlock tool={tool} t={t} />
      {!skipResult && (
        <div className={cn(tool.args.trim() && tool.args.trim() !== "{}" && "mt-2 border-t border-border pt-2")}>
          {tool.name === "grep" || tool.name === "glob" ? (
            <CommandOutputBody tool={tool} t={t} embedded />
          ) : (
            <ResultCard tool={tool} t={t} embedded />
          )}
        </div>
      )}
    </div>
  );
}

export function ToolRow({ tool: originalTool, t, dimmed, onOpenFile }: RowProps) {
  // device_tool returns the inner tool's output unchanged. Use its schema for
  // presentation only; retain the original call ID, result, and device label.
  const remote = originalTool.name === "device_tool" ? parseArgs(originalTool.args) : null;
  const remoteArgs = remote?.arguments;
  const isRemote = typeof remote?.device === "string" && typeof remote?.tool === "string"
    && remoteArgs !== null && typeof remoteArgs === "object" && !Array.isArray(remoteArgs);
  const tool = isRemote
    ? { ...originalTool, name: remote.tool as string, args: JSON.stringify(remoteArgs) }
    : originalTool;
  const device = isRemote ? remote.device as string : null;
  /* bb terminalFrontierRowIds: running command rows stay expanded and
   * collapse when settled; userOpen ?? auto makes a manual toggle stick. */
  const [userOpen, setUserOpen] = useState<boolean | null>(null);
  const kind = workKindOf(tool.name);
  const open = userOpen ?? (kind === "command" && !tool.done);
  const stats =
    kind === "file-change" && tool.diff ? diffStatsOf(tool.diff) : null;
  const durationMs = toolDurationMs(tool);
  const pathArg =
    kind === "file-read" || kind === "file-change" || kind === "search"
      ? pathArgOf(tool)
      : null;
  /* File paths use the same right-panel preview regardless of whether the
   * agent read or edited the file. */
  const pathHandler = onOpenFile;
  const pathLink =
    pathArg !== null && pathHandler
      ? { path: pathArg, open: pathHandler }
      : null;
  const runningTool = !tool.done;
  const trailing = (
    <>
      {device && (
        <span className="max-w-28 shrink truncate text-xs text-muted-foreground" title={device}>
          {device}
        </span>
      )}
      {stats && (
        <span className="shrink-0 tabular-nums">
          {stats.added > 0 && (
            <span className="text-diff-added">+{stats.added}</span>
          )}
          {stats.added > 0 && stats.removed > 0 && " "}
          {stats.removed > 0 && (
            <span className="text-diff-removed">-{stats.removed}</span>
          )}
        </span>
      )}
      {durationMs !== null && durationMs > 1000 && (
        <span className="shrink-0 tabular-nums text-muted-foreground">
          {formatDuration(durationMs)}
        </span>
      )}
      {runningTool ? (
        <Icon name="Spinner" className="size-3.5 shrink-0 animate-spin motion-reduce:animate-none" />
      ) : tool.isError ? (
        <Icon
          name="CircleX"
          className="size-3.5 shrink-0 text-destructive-text"
        />
      ) : (
        <Icon name="CircleCheck" className="size-3.5 shrink-0 text-success-foreground" />
      )}
      <Icon
        name="ChevronRight"
        className={cn(
          "pointer-events-none size-3 shrink-0 origin-center text-subtle-foreground/60 transition-[opacity,rotate] duration-200 ease-out",
          open
            ? "rotate-90"
            : "opacity-0 group-hover/toggle:opacity-100 group-focus-within/toggle:opacity-100 pointer-coarse:opacity-100",
        )}
      />
    </>
  );
  return (
    <div className={cn("w-full", dimmed && !open && PAST_ROW_DIM_CLASS)}>
      {pathLink ? (
        <div className="group/toggle flex w-full max-w-full items-center gap-1 overflow-hidden px-2 py-0 text-left text-sm leading-5 text-muted-foreground transition-colors hover:text-foreground">
          <button
            type="button"
            onClick={() => setUserOpen(!open)}
            aria-expanded={open}
            className="inline-flex shrink-0 cursor-pointer items-center gap-1 text-left focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring rounded-sm"
          >
            <ToolIcon
              name={tool.name}
              className="size-3.5 shrink-0 text-muted-foreground"
            />
            <span className="shrink-0">{rowVerb(tool, t)}</span>
          </button>
          <button
            type="button"
            title={pathLink.path}
            onClick={() => pathLink.open(pathLink.path)}
            className="min-w-0 flex-1 cursor-pointer truncate text-left font-medium text-foreground underline-offset-2 hover:underline focus-visible:underline focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring rounded-sm"
          >
            {rowTarget(tool)}
          </button>
          <button
            type="button"
            onClick={() => setUserOpen(!open)}
            aria-expanded={open}
            aria-label={rowVerb(tool, t)}
            className="inline-flex shrink-0 cursor-pointer items-center gap-1 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring rounded-sm"
          >
            {trailing}
          </button>
        </div>
      ) : (
        <button
          type="button"
          onClick={() => setUserOpen(!open)}
          aria-expanded={open}
          className="group/toggle flex w-full max-w-full cursor-pointer items-center gap-1 overflow-hidden px-2 py-0 text-left text-sm leading-5 text-muted-foreground transition-colors hover:text-foreground"
        >
          <ToolIcon
            name={tool.name}
            className="size-3.5 shrink-0 text-muted-foreground"
          />
          <span className="shrink-0">{rowVerb(tool, t)}</span>
          <span className="min-w-0 flex-1 truncate font-medium text-foreground opacity-70">
            {rowTarget(tool)}
          </span>
          {trailing}
        </button>
      )}
      <DisclosureBody open={open}>
        <div className="flex flex-col gap-1.5 px-2 pb-1 pt-0.5">
          <ToolRowBody tool={tool} t={t} onOpenFile={onOpenFile} />
        </div>
      </DisclosureBody>
    </div>
  );
}

/* bb step/bundle summary: a settled run of ≥BUNDLE_MIN same-kind tools
 * collapses into one summary row ("Explored 5 files"); expanding renders
 * each tool as a nested ToolRow with no extra indent beyond the seam. The
 * root dim already covers nested rows, so they are not dimmed again. */
export function ToolBundleRow({
  bundle,
  t,
  dimmed,
  onOpenFile,
}: {
  bundle: ToolBundle;
  t: Translator;
  dimmed?: boolean;
  onOpenFile?: (path: string) => void;
}) {
  const [open, setOpen] = useState(false);
  return (
    <div className={cn("w-full", dimmed && !open && PAST_ROW_DIM_CLASS)}>
      <button
        type="button"
        onClick={() => setOpen((o) => !o)}
        aria-expanded={open}
        className="group/toggle flex w-full max-w-full cursor-pointer items-center gap-1 overflow-hidden px-2 py-0 text-left text-sm leading-5 text-muted-foreground transition-colors hover:text-foreground"
      >
        <ToolIcon
          name={bundle.tools[0].name}
          className="size-3.5 shrink-0 text-muted-foreground"
        />
        <span className="shrink-0">{bundleSegment(bundle, t)}</span>
        <span className="min-w-0 flex-1" />
        <Icon
          name="ChevronRight"
          className={cn(
            "pointer-events-none size-3 shrink-0 origin-center text-subtle-foreground/60 transition-[opacity,rotate] duration-200 ease-out",
            open
              ? "rotate-90"
              : "opacity-0 group-hover/toggle:opacity-100 group-focus-visible/toggle:opacity-100 pointer-coarse:opacity-100",
          )}
        />
      </button>
      <DisclosureBody open={open}>
        <div className="flex flex-col">
          {bundle.tools.map((tool) => (
            <ToolRow
              key={tool.id}
              tool={tool}
              t={t}
              onOpenFile={onOpenFile}
            />
          ))}
        </div>
      </DisclosureBody>
    </div>
  );
}
