import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { fetchIdentitySnapshot, type DeviceInfo, type IdentityRecord } from "../lib/api";
import { useI18n } from "../lib/i18n";
import { cn } from "../lib/utils";
import { Badge } from "./badge";
import { Button } from "./button";
import {
  Dialog,
  DialogContent,
  DialogDescription,
  DialogHeader,
  DialogTitle,
} from "./dialog";
import { Icon } from "./icon";
import { Input } from "./input";
import { StatusDot } from "./monitor/status-dot";
import type { DeviceOfflineMode, DeviceOfflineTarget } from "./device-offline-dialog";
import type { DeviceRenameTarget } from "./device-rename-dialog";

type IdentityFilter = "all" | "online" | "offline" | "revoked";

export function DeviceIdentitiesDialog({
  open,
  onClose,
  onlineIdentities,
  onlineDevices,
  refreshKey = 0,
  onSelectRename,
  onSelectOffline,
}: {
  open: boolean;
  onClose: () => void;
  onlineIdentities?: ReadonlySet<string>;
  onlineDevices?: ReadonlyMap<string, DeviceInfo>;
  refreshKey?: number;
  onSelectRename: (target: DeviceRenameTarget) => void;
  onSelectOffline: (target: DeviceOfflineTarget, initialMode?: DeviceOfflineMode) => void;
}) {
  const { t } = useI18n();
  const tRef = useRef(t);
  tRef.current = t;
  const [records, setRecords] = useState<IdentityRecord[]>([]);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState("");
  const [query, setQuery] = useState("");
  const [filter, setFilter] = useState<IdentityFilter>("all");

  const load = useCallback(async (signal?: AbortSignal) => {
    setLoading(true);
    setError("");
    try {
      const snap = await fetchIdentitySnapshot({ signal, auditLimit: 0 });
      if (signal?.aborted) return;
      setRecords(Array.isArray(snap.devices) ? snap.devices : []);
    } catch (err) {
      if (signal?.aborted) return;
      setError(err instanceof Error ? err.message : tRef.current("common.error"));
    } finally {
      if (!signal?.aborted) setLoading(false);
    }
  }, []);

  useEffect(() => {
    if (!open) return;
    const ac = new AbortController();
    void load(ac.signal);
    return () => ac.abort();
  }, [open, refreshKey, load]);

  const isIdentityOnline = useCallback(
    (identity: string) =>
      Boolean(onlineDevices?.has(identity) || onlineIdentities?.has(identity)),
    [onlineDevices, onlineIdentities],
  );

  const liveDisplayNameFor = useCallback(
    (rec: IdentityRecord) => {
      if (rec.displayName) return rec.displayName;
      const live = onlineDevices?.get(rec.identity);
      return live?.displayName && live.displayName !== rec.clientId ? live.displayName : "";
    },
    [onlineDevices],
  );

  const counts = useMemo(() => {
    let online = 0;
    let offline = 0;
    let revoked = 0;
    for (const rec of records) {
      if (rec.revoked) {
        revoked++;
      } else if (isIdentityOnline(rec.identity)) {
        online++;
      } else {
        offline++;
      }
    }
    return { all: records.length, online, offline, revoked };
  }, [records, isIdentityOnline]);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return records
      .filter((rec) => {
        const isOnline = !rec.revoked && isIdentityOnline(rec.identity);
        if (filter === "online" && !isOnline) return false;
        if (filter === "offline" && (rec.revoked || isOnline)) return false;
        if (filter === "revoked" && !rec.revoked) return false;
        if (!q) return true;
        const displayName = liveDisplayNameFor(rec);
        return (
          rec.clientId.toLowerCase().includes(q) ||
          displayName.toLowerCase().includes(q) ||
          rec.identity.toLowerCase().includes(q)
        );
      })
      .sort((a, b) => {
        const rank = (rec: IdentityRecord) =>
          rec.revoked ? 2 : isIdentityOnline(rec.identity) ? 0 : 1;
        const diff = rank(a) - rank(b);
        return diff !== 0 ? diff : a.clientId.localeCompare(b.clientId);
      });
  }, [records, isIdentityOnline, liveDisplayNameFor, filter, query]);

  const filters: { id: IdentityFilter; label: string; count: number }[] = [
    { id: "all", label: t("region.all"), count: counts.all },
    { id: "online", label: t("common.online"), count: counts.online },
    { id: "offline", label: t("common.offline"), count: counts.offline },
    { id: "revoked", label: t("device.statusRevoked"), count: counts.revoked },
  ];

  return (
    <Dialog open={open} onOpenChange={(next) => { if (!next) onClose(); }}>
      <DialogContent className="sm:max-w-2xl">
        <DialogHeader>
          <DialogTitle className="flex items-center gap-2">
            <Icon name="Key" className="size-4 text-muted-foreground" />
            <span>{t("device.identitiesTitle")}</span>
          </DialogTitle>
          <DialogDescription>{t("device.identitiesDesc")}</DialogDescription>
        </DialogHeader>

        <div className="min-w-0 space-y-3">
          <div className="flex items-center gap-2">
            <div className="relative min-w-0 flex-1">
              <Icon
                name="Search"
                className="pointer-events-none absolute left-2.5 top-1/2 size-3.5 -translate-y-1/2 text-muted-foreground"
              />
              <Input
                value={query}
                onChange={(e) => setQuery(e.target.value)}
                placeholder={t("device.identitiesSearch")}
                aria-label={t("device.identitiesSearch")}
                className="h-9 pl-8 text-sm sm:h-8 sm:text-xs max-md:pointer-coarse:h-10 max-md:pointer-coarse:text-base"
              />
            </div>
            <Button
              type="button"
              variant="outline"
              size="sm"
              className="h-9 shrink-0 sm:h-8 max-md:pointer-coarse:h-10"
              disabled={loading}
              aria-label={t("files.refresh")}
              onClick={() => void load()}
            >
              <Icon name="Refresh" className={cn("size-3.5", loading && "animate-spin motion-reduce:animate-none")} />
              <span className="hidden sm:inline">{t("files.refresh")}</span>
            </Button>
          </div>

          <div className="scrollbar-none flex flex-nowrap items-center gap-1.5 overflow-x-auto pb-0.5 sm:flex-wrap sm:pb-0">
            {filters.map((item) => (
              <button
                key={item.id}
                type="button"
                aria-pressed={filter === item.id}
                onClick={() => setFilter(item.id)}
                className={cn(
                  "inline-flex h-8 shrink-0 cursor-pointer items-center gap-1.5 rounded-full border px-2.5 text-xs transition-colors sm:h-7 max-md:pointer-coarse:h-9",
                  filter === item.id
                    ? "border-primary/40 bg-primary/10 font-medium text-foreground"
                    : "border-border-seam bg-card text-muted-foreground hover:bg-state-hover hover:text-foreground",
                )}
              >
                <span>{item.label}</span>
                <span className="font-mono text-2xs tabular-nums opacity-75">{item.count}</span>
              </button>
            ))}
          </div>

          {error && (
            <div
              role="alert"
              className="rounded-md border border-destructive/40 bg-destructive/5 px-3 py-2 text-xs text-destructive-text"
            >
              {error}
            </div>
          )}

          <div className="scrollbar-thin max-h-[46dvh] divide-y divide-border-seam overflow-y-auto rounded-md border border-border-seam bg-surface-raised/30 sm:max-h-[52dvh]">
            {loading && records.length === 0 ? (
              <div className="flex items-center justify-center gap-2 py-10 text-xs text-muted-foreground">
                <Icon name="Spinner" className="size-4 animate-spin motion-reduce:animate-none" />
                <span>{t("common.loading")}</span>
              </div>
            ) : filtered.length === 0 ? (
              <div className="py-10 text-center text-xs text-muted-foreground">
                {records.length === 0 ? t("device.identitiesEmpty") : t("rail.noMatches")}
              </div>
            ) : (
              filtered.map((rec) => {
                const isOnline = !rec.revoked && isIdentityOnline(rec.identity);
                const resolvedDisplayName = liveDisplayNameFor(rec);
                const primaryName = resolvedDisplayName || rec.clientId;
                return (
                  <div
                    key={rec.identity}
                    className="flex flex-col gap-2.5 px-3 py-3 text-xs sm:flex-row sm:items-center sm:justify-between sm:gap-2 sm:py-2.5"
                  >
                    <div className="flex min-w-0 flex-1 items-start gap-2.5">
                      <StatusDot
                        online={isOnline}
                        tone={rec.revoked ? "destructive" : isOnline ? "success" : "muted"}
                        pulse={isOnline}
                        className="mt-1.5 size-2 shrink-0"
                      />
                      <div className="min-w-0 flex-1">
                        <div className="flex flex-wrap items-center gap-1.5">
                          <span className="min-w-0 truncate font-medium text-foreground">{primaryName}</span>
                          {resolvedDisplayName && resolvedDisplayName !== rec.clientId && (
                            <span className="min-w-0 truncate font-mono text-2xs text-muted-foreground">
                              {rec.clientId}
                            </span>
                          )}
                          <Badge
                            variant="outline"
                            className={cn(
                              "shrink-0 border-transparent px-1.5 py-0 text-2xs",
                              rec.revoked
                                ? "bg-destructive/15 text-destructive-text"
                                : isOnline
                                  ? "bg-success/15 text-success-foreground"
                                  : "bg-surface-recessed text-muted-foreground",
                            )}
                          >
                            {rec.revoked
                              ? t("device.statusRevoked")
                              : isOnline
                                ? t("common.online")
                                : t("common.offline")}
                          </Badge>
                        </div>
                        <div className="mt-0.5 truncate font-mono text-2xs text-muted-foreground">
                          {rec.identity.slice(0, 16)}…
                        </div>
                      </div>
                    </div>

                    {!rec.revoked && (
                      <div className="grid w-full grid-cols-2 gap-2 sm:flex sm:w-auto sm:shrink-0 sm:items-center sm:gap-1">
                        <Button
                          type="button"
                          variant="outline"
                          size="sm"
                          className="h-9 gap-1 px-2 text-xs sm:h-7 max-md:pointer-coarse:h-9"
                          onClick={() =>
                            onSelectRename({
                              id: rec.clientId,
                              displayName: resolvedDisplayName,
                              deviceIdentity: rec.identity,
                              online: isOnline,
                            })
                          }
                        >
                          <Icon name="Edit" className="size-3.5 sm:size-3" />
                          <span className="truncate">{t("device.rename")}</span>
                        </Button>
                        <Button
                          type="button"
                          variant="outline"
                          size="sm"
                          className="h-9 gap-1 px-2 text-xs text-destructive-text hover:border-destructive/40 hover:bg-destructive/10 hover:text-destructive-text sm:h-7 max-md:pointer-coarse:h-9"
                          onClick={() =>
                            onSelectOffline(
                              {
                                id: rec.clientId,
                                displayName: resolvedDisplayName,
                                deviceIdentity: rec.identity,
                                online: isOnline,
                              },
                              isOnline ? "offline" : "revoke",
                            )
                          }
                        >
                          <Icon name="Unavailable" className="size-3.5 sm:size-3" />
                          <span className="truncate">{isOnline ? t("device.offline") : t("device.revoke")}</span>
                        </Button>
                      </div>
                    )}
                  </div>
                );
              })
            )}
          </div>
        </div>
      </DialogContent>
    </Dialog>
  );
}
