import { useEffect, useRef, useState } from "react";
import { useNavigate } from "react-router-dom";
import { agentConversationURL } from "../../lib/agent-route";
import { cn } from "../../lib/utils";
import { Button } from "../button";
import { COARSE_POINTER_HEADER_ICON_BUTTON_CLASS } from "../coarse-pointer-sizing";
import { Icon } from "../icon";
import { Input } from "../input";
import { Popover, PopoverContent, PopoverTrigger } from "../popover";
import { Switch } from "../switch";
import { Tooltip, TooltipContent, TooltipTrigger } from "../tooltip";
import { nextKey } from "./protocol";
import { requestWorkspace } from "./workspace-history";
import type { ThreadSinkOps } from "./thread-sink";
import type { Translator } from "./types";

interface Hit { thread: string; messageId: string; title: string; snippet: string }

/** Only the authenticated device connection supplied by this pane is searched. */
export function HistorySearch({
  device,
  thread,
  ready,
  ops,
  sendRaw,
  t,
  triggerVariant = "compact",
  align = "start",
}: {
  device: string;
  thread: string;
  ready: boolean;
  ops: ThreadSinkOps;
  sendRaw: (frame: Record<string, unknown>) => boolean;
  t: Translator;
  triggerVariant?: "icon" | "compact";
  align?: "start" | "end";
}) {
  const navigate = useNavigate();
  const [open, setOpen] = useState(false);
  const [q, setQuery] = useState("");
  const [all, setAll] = useState(false);
  const [hits, setHits] = useState<Hit[]>([]);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const inputRef = useRef<HTMLInputElement>(null);
  useEffect(() => { setQuery(""); setHits([]); setError(""); }, [device, thread]);
  useEffect(() => {
    if (!open) return;
    const frame = requestAnimationFrame(() => inputRef.current?.focus());
    return () => cancelAnimationFrame(frame);
  }, [open]);
  useEffect(() => {
    setHits([]); setError(""); setBusy(false);
    if (!open || !ready || !q.trim()) return;
    setBusy(true);
    let cancel = () => {};
    const timer = window.setTimeout(() => {
      cancel = requestWorkspace(ops.workspaceReplies.current, sendRaw,
        { op: "search_history", id: `search-${nextKey()}`, q: q.trim(), ...(all ? {} : { thread }) }, reply => {
          setBusy(false);
          if (!reply || reply.error) { setError(reply?.code === "timeout" ? t("agent.workspaceTimeout") : String(reply?.error || t("agent.workspaceDisconnected"))); return; }
          setHits((Array.isArray(reply.hits) ? reply.hits : []).filter((hit): hit is Hit => !!hit && typeof hit === "object" && typeof hit.thread === "string" && typeof hit.messageId === "string"));
        });
    }, 300);
    return () => { window.clearTimeout(timer); cancel(); };
  }, [q, all, open, ready, device, thread, ops, sendRaw, t]);

  const trigger = triggerVariant === "icon" ? (
    <Tooltip>
      <TooltipTrigger asChild>
        <PopoverTrigger asChild>
          <Button
            variant="ghost"
            size="icon"
            disabled={!ready}
            aria-label={t("agent.searchHistory")}
            className={cn(
              COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
              "shrink-0 text-muted-foreground hover:text-foreground",
              open && "bg-state-hover text-foreground",
            )}
          >
            <Icon name="Search" className="size-4" />
          </Button>
        </PopoverTrigger>
      </TooltipTrigger>
      <TooltipContent>{t("agent.searchHistory")}</TooltipContent>
    </Tooltip>
  ) : (
    <PopoverTrigger asChild>
      <Button
        variant="ghost"
        size="sm"
        disabled={!ready}
        className={cn(
          "h-7 gap-1.5 px-2 text-xs text-muted-foreground hover:text-foreground",
          open && "bg-state-hover text-foreground",
        )}
      >
        <Icon name="Search" className="size-3.5 shrink-0" />
        <span>{t("agent.searchHistory")}</span>
      </Button>
    </PopoverTrigger>
  );

  return <Popover open={open} onOpenChange={setOpen}>
    {trigger}
    <PopoverContent className="w-80 p-3" align={align}>
      <div className="flex w-full flex-col gap-2.5">
        <div className="relative">
          <Icon name="Search" className="pointer-events-none absolute top-1/2 left-2.5 size-3.5 -translate-y-1/2 text-muted-foreground" />
          <Input
            ref={inputRef}
            value={q}
            maxLength={500}
            className="h-8 pr-7 pl-8 text-xs"
            onChange={event => setQuery(event.target.value)}
            placeholder={t("agent.searchHistory")}
            aria-label={t("agent.searchHistory")}
          />
          {q && (
            <button
              type="button"
              aria-label={t("agent.clearSearch")}
              onClick={() => { setQuery(""); inputRef.current?.focus(); }}
              className="absolute top-1/2 right-1.5 flex size-5 -translate-y-1/2 cursor-pointer items-center justify-center rounded-sm text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground"
            >
              <Icon name="X" className="size-3.5" />
            </button>
          )}
        </div>
        <label className="flex cursor-pointer items-center gap-2 text-xs text-muted-foreground max-md:pointer-coarse:min-h-10">
          <Switch checked={all} onCheckedChange={setAll} aria-label={t("agent.searchDevice", { device })} />
          <span>{t("agent.searchDevice", { device })}</span>
        </label>
        {busy && (
          <p role="status" className="flex items-center gap-1.5 text-xs text-muted-foreground">
            <Icon name="Spinner" className="size-3.5 animate-spin motion-reduce:animate-none" />
            <span>{t("common.loading")}</span>
          </p>
        )}
        {error && <p role="alert" className="text-xs text-destructive-text">{error}</p>}
        {!busy && !error && q.trim() && !hits.length && (
          <p className="py-2 text-center text-xs text-muted-foreground">{t("agent.searchNoMessages")}</p>
        )}
        {hits.length > 0 && (
          <div className="max-h-72 space-y-1 overflow-y-auto">
            {hits.map(hit => (
              <button
                type="button"
                key={`${hit.thread}:${hit.messageId}`}
                className="block w-full cursor-pointer rounded-md border border-transparent px-2.5 py-2 text-left text-xs transition-colors hover:border-border-seam hover:bg-state-hover"
                onClick={() => {
                  navigate(agentConversationURL(device, hit.thread, new URLSearchParams({ message: hit.messageId })));
                  setOpen(false);
                }}
              >
                <strong className="block truncate font-medium text-foreground">{hit.title || hit.thread}</strong>
                <span className="mt-0.5 line-clamp-2 block whitespace-pre-wrap break-words text-muted-foreground">{hit.snippet}</span>
              </button>
            ))}
          </div>
        )}
      </div>
    </PopoverContent>
  </Popover>;
}
