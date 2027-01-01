import { useCallback, useContext, useEffect, useMemo, useState } from "react";
import { Link } from "react-router-dom";
import { DeviceList } from "./dashboard/DeviceList";
import { isUpdateAvailable } from "./dashboard/versions";
import { InstallCard } from "./dashboard/InstallCard";
import { ConnectionHintsCard } from "./dashboard/ConnectionHintsCard";
import {
  buildDeviceConnStrings,
  buildLegacyUpgradeCmd,
  DASHBOARD_VIEW_KEY,
  filterAndSortDevices,
  type ConnStrings,
  type DeviceSortKey,
  type DeviceViewMode,
  type ServerConfig,
  type UpdateNotice,
} from "./dashboard/helpers";
import {
  fallbackDownloadItems,
  type ClientDownloadItem,
} from "../lib/client-downloads";
import { MobileNavContext } from "../shell/AppShell";
import { useI18n } from "../lib/i18n";
import { useDevices } from "../lib/devices";
import {
  apiFetch,
  apiJSON,
  fetchLatestRelease,
  triggerClientUpdate,
  type ClientUpdateResult,
  type DeviceInfo,
} from "../lib/api";
import { cn } from "../lib/utils";
import { Button } from "../components/button";
import { Input } from "../components/input";
import { Card, CardHeader, CardTitle } from "../components/card";
import {
  Table,
  TableBody,
  TableCell,
  TableHead,
  TableHeader,
  TableRow,
} from "../components/table";
import { Icon } from "../components/icon";
import { CountryFlag } from "../components/country-flag";
import { RegionDialog, type RegionDialogTarget } from "../components/region-dialog";
import {
  DeviceRenameDialog,
  type DeviceRenameResult,
  type DeviceRenameTarget,
} from "../components/device-rename-dialog";
import {
  DeviceOfflineDialog,
  type DeviceOfflineMode,
  type DeviceOfflineResult,
  type DeviceOfflineTarget,
} from "../components/device-offline-dialog";
import { DeviceIdentitiesDialog } from "../components/device-identities-dialog";
import {
  DeviceSwitchFlavorDialog,
  type SwitchableFlavor,
} from "../components/device-switch-flavor-dialog";
import { SegmentedControl } from "../components/segmented-control";
import { useCopy } from "../lib/clipboard";
import { getRegionName, normalizeRegionCode } from "../lib/regions";
import { COARSE_POINTER_HEADER_ICON_BUTTON_CLASS } from "../components/coarse-pointer-sizing";

export function DashboardPage() {
  const i18n = useI18n();
  const t = i18n.t;
  const lang = i18n.lang || "en";
  const { open: openMobileNav } = useContext(MobileNavContext);
  const {
    devices,
    snapshot = devices,
    loading: devicesLoading,
    error: devicesError,
    refresh: refreshDevices,
  } = useDevices();
  const [deviceQuery, setDeviceQuery] = useState("");
  const [regionFilter, setRegionFilter] = useState("");
  const [regionTarget, setRegionTarget] = useState<RegionDialogTarget | null>(null);
  const [renameTarget, setRenameTarget] = useState<DeviceRenameTarget | null>(null);
  const [offlineRequest, setOfflineRequest] = useState<{
    target: DeviceOfflineTarget;
    initialMode?: DeviceOfflineMode;
  } | null>(null);
  const [identitiesOpen, setIdentitiesOpen] = useState(false);
  const [switchFlavorTarget, setSwitchFlavorTarget] = useState<DeviceInfo | null>(null);
  const [identitiesRefreshKey, setIdentitiesRefreshKey] = useState(0);
  const [reopenIdentities, setReopenIdentities] = useState(false);
  const [viewMode, setViewMode] = useState<DeviceViewMode>(() => {
    try {
      return localStorage.getItem(DASHBOARD_VIEW_KEY) === "grid" ? "grid" : "table";
    } catch {
      return "table";
    }
  });
  const [sortKey, setSortKey] = useState<DeviceSortKey>("default");
  const [sortDesc, setSortDesc] = useState(false);

  const handleViewMode = (mode: DeviceViewMode) => {
    setViewMode(mode);
    try {
      localStorage.setItem(DASHBOARD_VIEW_KEY, mode);
    } catch {
      /* ignore storage errors */
    }
  };

  const toggleSort = (key: DeviceSortKey) => {
    if (sortKey === key) {
      setSortDesc((prev) => !prev);
    } else {
      setSortKey(key);
      setSortDesc(key === "cpu" || key === "memory" || key === "disk" || key === "net");
    }
  };

  const [cfg, setCfg] = useState<Required<ServerConfig>>({
    sshPort: "2222",
    tcpPort: "8081",
    kcpPort: "8082",
    proxyAddr: "",
  });
  const [downloadItems, setDownloadItems] = useState<ClientDownloadItem[]>(() =>
    fallbackDownloadItems(),
  );
  const [configError, setConfigError] = useState("");
  const [latestReleaseTag, setLatestReleaseTag] = useState("");
  const [updatingDevices, setUpdatingDevices] = useState<Record<string, boolean>>({});
  const [updateNotice, setUpdateNotice] = useState<UpdateNotice | null>(null);
  const [copiedId, copy] = useCopy();

  useEffect(() => {
    const ac = new AbortController();
    fetchLatestRelease(ac.signal)
      .then((res) => {
        if (res?.tag) setLatestReleaseTag(res.tag);
      })
      .catch(() => {
        /* release lookup is optional */
      });
    Promise.resolve(apiFetch("/api/client-downloads", { signal: ac.signal }))
      .then(async (res) => {
        if (!res || !res.ok) return;
        const data = (await res.json()) as {
          items?: ClientDownloadItem[];
        };
        if (Array.isArray(data.items) && data.items.length > 0) {
          setDownloadItems(data.items);
        }
      })
      .catch(() => {
        /* fallback items are already loaded */
      });
    return () => ac.abort();
  }, []);

  /* Server config */
  useEffect(() => {
    apiJSON<ServerConfig>("/api/config")
      .then((c) => {
        setCfg((prev) => ({
          sshPort: c.sshPort ?? prev.sshPort,
          tcpPort: c.tcpPort ?? prev.tcpPort,
          kcpPort: c.kcpPort ?? prev.kcpPort,
          proxyAddr: c.proxyAddr === undefined ? prev.proxyAddr : c.proxyAddr,
        }));
      })
      .catch((error: unknown) => setConfigError(String(error)));
  }, []);

  const copyDeviceConnection = useCallback(
    async (d: DeviceInfo, kind: keyof ConnStrings) => {
      const s = await buildDeviceConnStrings(
        d,
        kind === "client" || kind === "full",
        cfg,
        t,
      );
      copy(`conn:${kind}:${d.id}`, s[kind]);
    },
    [copy, cfg, t],
  );

  const handleUpdateDevice = useCallback(
    async (d: DeviceInfo) => {
      const deviceName = d.displayName || d.id;
      setUpdatingDevices((prev) => ({ ...prev, [d.id]: true }));
      try {
        const res: ClientUpdateResult = await triggerClientUpdate(
          d.id,
          latestReleaseTag || undefined,
        );
        const target = res.targetVersion || latestReleaseTag || "latest";
        if (res.status === "updating") {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "success",
            text: t("index.updateTriggered", { device: deviceName, version: target }),
          });
          window.setTimeout(() => refreshDevices(), 4000);
          window.setTimeout(() => refreshDevices(), 10000);
        } else if (res.status === "up_to_date") {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "info",
            text: t("index.updateUpToDate", { device: deviceName }),
          });
        } else if (res.status === "legacy_unsupported") {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "warning",
            text: t("index.updateLegacy", {
              device: deviceName,
              version: d.version || res.currentVersion || "-",
            }),
            legacyCmd: buildLegacyUpgradeCmd(d),
          });
        } else if (res.status === "unsupported") {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "info",
            text: res.downloadUrl
              ? t("index.updateAndroid", { device: deviceName })
              : t("index.updateUnsupported", { device: deviceName }),
            downloadUrl: res.downloadUrl,
          });
        } else {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "error",
            text: `${deviceName}: ${res.message || t("common.error")}`,
          });
        }
      } catch (err) {
        setUpdateNotice({
          deviceId: d.id,
          deviceName,
          kind: "error",
          text: `${deviceName}: ${err instanceof Error ? err.message : t("common.error")}`,
        });
      } finally {
        setUpdatingDevices((prev) => {
          const next = { ...prev };
          delete next[d.id];
          return next;
        });
      }
    },
    [latestReleaseTag, refreshDevices, t],
  );

  const outdatedDevices = useMemo(
    () => snapshot.filter((d) => isUpdateAvailable(d.version, latestReleaseTag)),
    [snapshot, latestReleaseTag],
  );

  const handleUpdateAll = useCallback(async () => {
    const targets = outdatedDevices.filter((d) => d.canSelfUpdate);
    const list = targets.length > 0 ? targets : outdatedDevices.slice(0, 1);
    for (const d of list) {
      await handleUpdateDevice(d);
    }
  }, [handleUpdateDevice, outdatedDevices]);

  const regionCounts = useMemo(() => {
    const counts = new Map<string, number>();
    for (const d of snapshot) {
      const code = normalizeRegionCode(d.region?.countryCode);
      if (code) counts.set(code, (counts.get(code) ?? 0) + 1);
    }
    return [...counts.entries()]
      .sort((a, b) => (b[1] !== a[1] ? b[1] - a[1] : a[0].localeCompare(b[0])))
      .map(([code, count]) => ({ code, count, name: getRegionName(code, lang) }));
  }, [snapshot, lang]);

  useEffect(() => {
    if (regionFilter && !regionCounts.some((item) => item.code === regionFilter)) {
      setRegionFilter("");
    }
  }, [regionCounts, regionFilter]);

  const normalizedDeviceQuery = deviceQuery.trim().toLowerCase();
  const isFiltered = Boolean(normalizedDeviceQuery || regionFilter);
  const visibleDevices = useMemo(
    () =>
      filterAndSortDevices(
        devices,
        regionFilter,
        normalizedDeviceQuery,
        sortKey,
        sortDesc,
      ),
    [devices, normalizedDeviceQuery, regionFilter, sortKey, sortDesc],
  );

  const totalSessions = useMemo(
    () => devices.reduce((sum, d) => sum + Number(d.sessions ?? 0), 0),
    [devices],
  );
  const totalForwards = useMemo(
    () => devices.reduce((sum, d) => sum + Number(d.forwards ?? 0), 0),
    [devices],
  );
  const viewModeOptions = useMemo(
    () => [
      {
        value: "table" as const,
        label: <Icon name="ListView" className="size-3.5" />,
        ariaLabel: t("index.viewTable"),
        title: t("index.viewTable"),
      },
      {
        value: "grid" as const,
        label: <Icon name="GridView" className="size-3.5" />,
        ariaLabel: t("index.viewGrid"),
        title: t("index.viewGrid"),
      },
    ],
    [t],
  );
  const ariaSortFor = (key: DeviceSortKey): "ascending" | "descending" | "none" =>
    sortKey === key ? (sortDesc ? "descending" : "ascending") : "none";

  const onlineDevicesByIdentity = useMemo(() => {
    const map = new Map<string, DeviceInfo>();
    for (const d of snapshot) {
      if (d.deviceIdentity) map.set(d.deviceIdentity, d);
    }
    return map;
  }, [snapshot]);

  const handleOpenOfflineFromList = useCallback((target: DeviceOfflineTarget) => {
    setReopenIdentities(false);
    setOfflineRequest({ target, initialMode: "offline" });
  }, []);

  const handleOpenRenameFromList = useCallback((target: DeviceRenameTarget) => {
    setReopenIdentities(false);
    setRenameTarget(target);
  }, []);

  const handleDeviceRenamed = useCallback(
    (result: DeviceRenameResult) => {
      const label = result.newDisplayName || result.newClientId;
      setUpdateNotice({
        deviceId: result.newClientId,
        deviceName: label,
        kind: "success",
        text: t("device.renameSuccess", { device: label }),
      });
      setIdentitiesRefreshKey((k) => k + 1);
      refreshDevices();
      window.setTimeout(() => refreshDevices(), 1500);
      window.setTimeout(() => refreshDevices(), 4000);
    },
    [refreshDevices, t],
  );

  const handleDeviceOfflineCompleted = useCallback(
    (result: DeviceOfflineResult) => {
      const label = result.displayName || result.id;
      setUpdateNotice({
        deviceId: result.id,
        deviceName: label,
        kind: result.mode === "revoke" ? "warning" : "info",
        text:
          result.mode === "revoke"
            ? t("device.revokeSuccess", { device: label })
            : t("device.offlineSuccess", { device: label }),
      });
      setIdentitiesRefreshKey((k) => k + 1);
      refreshDevices();
    },
    [refreshDevices, t],
  );

  const handleDeviceSwitchedFlavor = useCallback(
    (device: DeviceInfo, flavor: SwitchableFlavor, res: ClientUpdateResult) => {
      const deviceName = device.displayName || device.id;
      const flavorLabel =
        flavor === "go"
          ? t("device.switchFlavorGo")
          : flavor === "rust"
            ? t("device.switchFlavorRust")
            : t("device.switchFlavorNx");
      const version = res.targetVersion || latestReleaseTag || "latest";
      setUpdateNotice({
        deviceId: device.id,
        deviceName,
        kind: "success",
        text: t("device.switchFlavorTriggered", {
          device: deviceName,
          flavor: flavorLabel,
          version,
        }),
      });
      window.setTimeout(() => refreshDevices(), 2500);
      window.setTimeout(() => refreshDevices(), 6000);
      window.setTimeout(() => refreshDevices(), 12000);
      window.setTimeout(() => refreshDevices(), 20000);
    },
    [latestReleaseTag, refreshDevices, t],
  );

  const listProps = {
    devices: visibleDevices,
    latestReleaseTag,
    updatingDevices,
    copiedId,
    setRegionTarget,
    setRenameTarget: handleOpenRenameFromList,
    setOfflineTarget: handleOpenOfflineFromList,
    setSwitchFlavorTarget,
    copyDeviceConnection,
    handleUpdateDevice,
  };

  return (
    <div className="page-content-wide mx-auto max-w-[1720px]">
      {/* Heading */}
      <div className="flex flex-wrap items-end justify-between gap-3">
        <div className="min-w-0">
          <div className="flex items-center gap-2">
            <button
              type="button"
              aria-label={t("nav.label")}
              onClick={() => openMobileNav()}
              className={cn(
                COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
                "flex shrink-0 cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground md:hidden",
              )}
            >
              <Icon name="PanelLeft" className="size-5" />
            </button>
            <h1 className="page-title">
              <span>
                <span className="text-timeline-accent">RDev</span>{" "}
                {t("index.heading")}
              </span>
            </h1>
          </div>
          <p className="mt-1 text-sm text-muted-foreground">
            {t("index.subtitle")}
          </p>
        </div>

        <div className="flex flex-wrap items-center gap-2 text-xs">
          <Link
            to="/sessions"
            className="inline-flex h-8 items-center gap-1.5 rounded-full border border-border/70 bg-[var(--surface)] px-3 text-muted-foreground transition-colors hover:bg-[var(--surface-2)] hover:text-foreground focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring/40 max-md:pointer-coarse:h-10"
          >
            <Icon name="Terminal" className="size-3.5" />
            <span>{t("index.activeSessions")}</span>
            <span className="font-mono font-semibold tabular-nums text-foreground">
              {totalForwards > 0 ? `${totalSessions}/${totalForwards}` : totalSessions}
            </span>
          </Link>
          {latestReleaseTag && (
            <span
              className={cn(
                "inline-flex h-8 items-center gap-1.5 rounded-full border px-3 font-mono text-2xs font-medium",
                outdatedDevices.length > 0
                  ? "border-transparent bg-[var(--waiting-tint)] text-[var(--waiting)]"
                  : "border-border/70 bg-[var(--surface)] text-muted-foreground",
              )}
            >
              {t("index.latestRelease", { version: latestReleaseTag })}
            </span>
          )}
        </div>
      </div>

      {devicesError && (
        <div role="alert" className="flex flex-wrap items-center gap-2 rounded-md border border-destructive/40 bg-destructive/5 p-3 text-sm text-destructive-text">
          <span className="min-w-0 flex-1 break-words">{t("common.error")}: {devicesError}</span>
          <Button variant="outline" size="sm" onClick={refreshDevices}>
            <Icon name="Refresh" />{t("files.refresh")}
          </Button>
        </div>
      )}
      {configError && (
        <p role="alert" className="break-words text-sm text-destructive-text">{t("index.installTitle")} · {t("common.error")}: {configError}</p>
      )}

      {/* Devices */}
      <Card className="min-w-0 overflow-hidden">
        <CardHeader className="flex-row flex-wrap items-center justify-between gap-2 space-y-0 border-b border-border-seam px-4 py-3">
          <CardTitle className="flex items-center gap-2 text-sm font-semibold">
            <Icon name="Radio" className="size-4 text-muted-foreground" />
            <span>{t("index.onlineDevices")}</span>
            <span className="rounded-full bg-surface-recessed px-2 py-0.5 text-2xs font-medium tabular-nums text-muted-foreground">
              {isFiltered ? `${visibleDevices.length}/${devices.length}` : devices.length}
            </span>
          </CardTitle>
          <div className={cn("flex flex-wrap items-center gap-2", (devices.length > 0 || deviceQuery.length > 0) && "w-full sm:w-auto")}>
            {outdatedDevices.length > 0 && (
              <Button
                variant="outline"
                size="sm"
                className="h-8 gap-1.5 border-attention/50 px-2.5 text-xs text-warning-text hover:bg-attention/10 max-md:pointer-coarse:h-10"
                disabled={Object.keys(updatingDevices).length > 0}
                onClick={handleUpdateAll}
              >
                <Icon
                  name={Object.keys(updatingDevices).length > 0 ? "Spinner" : "ArrowUp"}
                  className={cn(
                    "size-3.5",
                    Object.keys(updatingDevices).length > 0 && "animate-spin motion-reduce:animate-none",
                  )}
                />
                <span>{t("index.updateAll", { n: outdatedDevices.length })}</span>
              </Button>
            )}
            {(devices.length > 0 || deviceQuery.length > 0) && (
              <div className="relative min-w-0 basis-full sm:w-64 sm:flex-none">
                <Icon name="Search" className="pointer-events-none absolute left-2.5 top-1/2 size-3.5 -translate-y-1/2 text-muted-foreground" />
                <Input
                  value={deviceQuery}
                  onChange={(e) => setDeviceQuery(e.target.value)}
                  aria-label={t("rail.search")}
                  placeholder={t("rail.search")}
                  className="h-8 pl-8 text-xs max-md:pointer-coarse:h-10"
                />
              </div>
            )}
            <SegmentedControl
              value={viewMode}
              options={viewModeOptions}
              onChange={handleViewMode}
              ariaLabel={t("index.viewMode")}
              itemClassName="w-7 px-0 max-md:pointer-coarse:w-9"
            />
            <Button
              variant="outline"
              size="sm"
              className="h-8 gap-1.5 px-2.5 max-md:pointer-coarse:h-10"
              aria-label={t("device.identitiesButton")}
              onClick={() => setIdentitiesOpen(true)}
            >
              <Icon name="Key" className="size-3.5" />
              <span>{t("device.identitiesButton")}</span>
            </Button>
            <Button
              variant="outline"
              size="sm"
              className="h-8 max-md:pointer-coarse:h-10"
              disabled={devicesLoading}
              aria-label={t("files.refresh")}
              onClick={refreshDevices}
            >
              <Icon name="Refresh" className={cn(devicesLoading && "animate-spin motion-reduce:animate-none")} />
              <span className="hidden sm:inline">{t("files.refresh")}</span>
            </Button>
          </div>
        </CardHeader>

        {regionCounts.length > 0 && (
          <div
            role="group"
            aria-label={t("region.filterLabel")}
            data-region-filter-bar=""
            className="scrollbar-none flex items-center gap-1.5 overflow-x-auto border-b border-border-seam/70 bg-surface-raised/35 px-4 py-2"
          >
            <button
              type="button"
              aria-pressed={regionFilter === ""}
              onClick={() => setRegionFilter("")}
              className={cn(
                "inline-flex h-7 shrink-0 cursor-pointer items-center gap-1.5 rounded-full border px-2.5 text-xs transition-colors max-md:pointer-coarse:h-9",
                regionFilter === ""
                  ? "border-primary/40 bg-primary/10 font-medium text-foreground"
                  : "border-border-seam bg-card text-muted-foreground hover:bg-state-hover hover:text-foreground",
              )}
            >
              <span>{t("region.all")}</span>
              <span className="font-mono text-2xs tabular-nums opacity-75">{devices.length}</span>
            </button>
            {regionCounts.map((item) => {
              const active = regionFilter === item.code;
              return (
                <button
                  key={item.code}
                  type="button"
                  aria-pressed={active}
                  onClick={() => setRegionFilter(active ? "" : item.code)}
                  className={cn(
                    "inline-flex h-7 shrink-0 cursor-pointer items-center gap-1.5 rounded-full border px-2.5 text-xs transition-colors max-md:pointer-coarse:h-9",
                    active
                      ? "border-primary/40 bg-primary/10 font-medium text-foreground"
                      : "border-border-seam bg-card text-muted-foreground hover:bg-state-hover hover:text-foreground",
                  )}
                >
                  <CountryFlag code={item.code} />
                  <span>{item.name}</span>
                  <span className="font-mono text-2xs tabular-nums opacity-75">{item.count}</span>
                </button>
              );
            })}
          </div>
        )}

        {updateNotice && (
          <div
            role="status"
            className={cn(
              "flex flex-wrap items-center justify-between gap-2 border-b border-border-seam px-4 py-2.5 text-xs",
              updateNotice.kind === "error"
                ? "bg-destructive/5 text-destructive-text"
                : updateNotice.kind === "warning"
                  ? "bg-attention/10 text-warning-text"
                  : updateNotice.kind === "success"
                    ? "bg-success/10 text-success-foreground"
                    : "bg-muted/40 text-foreground",
            )}
          >
            <span className="min-w-0 flex-1 break-words">{updateNotice.text}</span>
            <div className="flex shrink-0 flex-wrap items-center gap-1.5">
              {updateNotice.legacyCmd && (
                <>
                  <Button
                    variant="outline"
                    size="sm"
                    className="h-7 gap-1 px-2 text-xs"
                    onClick={() => copy(`upgrade:${updateNotice.deviceId}`, updateNotice.legacyCmd!)}
                  >
                    <Icon
                      name={copiedId === `upgrade:${updateNotice.deviceId}` ? "Check" : "Copy"}
                      className="size-3.5"
                    />
                    {copiedId === `upgrade:${updateNotice.deviceId}`
                      ? t("common.copied")
                      : t("index.copyUpgradeCmd")}
                  </Button>
                  <Button variant="outline" size="sm" className="h-7 gap-1 px-2 text-xs" asChild>
                    <Link to={`/terminal?device=${encodeURIComponent(updateNotice.deviceId)}`}>
                      <Icon name="Terminal" className="size-3.5" />
                      {t("index.openTerminal")}
                    </Link>
                  </Button>
                </>
              )}
              {updateNotice.downloadUrl && (
                <Button variant="outline" size="sm" className="h-7 gap-1 px-2 text-xs" asChild>
                  <a href={updateNotice.downloadUrl}>
                    <Icon name="Download" className="size-3.5" />
                    {t("index.androidDownloadApk")}
                  </a>
                </Button>
              )}
              <Button
                variant="ghost"
                size="icon"
                className="size-6"
                aria-label={t("common.close")}
                onClick={() => setUpdateNotice(null)}
              >
                <Icon name="X" className="size-3.5" />
              </Button>
            </div>
          </div>
        )}

        {viewMode === "grid" ? (
          visibleDevices.length === 0 ? (
            <div className="flex h-32 items-center justify-center text-center">
              <div className="flex flex-col items-center gap-2 text-muted-foreground" role="status">
                {devicesLoading && devices.length === 0 ? (
                  <>
                    <Icon name="Spinner" className="size-6 animate-spin motion-reduce:animate-none" />
                    <span className="text-sm">{t("common.loading")}</span>
                  </>
                ) : (
                  <>
                    <Icon name={isFiltered ? "Search" : "Radio"} className="size-8 opacity-30" />
                    <span className="text-sm">
                      {devicesError
                        ? t("common.error")
                        : isFiltered
                          ? t("rail.noMatches")
                          : t("index.waitingDevices")}
                    </span>
                  </>
                )}
              </div>
            </div>
          ) : (
            <DeviceList {...listProps} grid />
          )
        ) : (
          <Table aria-label={t("index.onlineDevices")} className="block md:table">
            <TableHeader className="hidden md:table-header-group">
              <TableRow>
                <TableHead className="min-w-[168px] whitespace-nowrap first:pl-4 md:w-[22%]" aria-sort={ariaSortFor("name")}>
                  <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("name")}>
                    {t("index.deviceId")}
                    {sortKey === "name" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                  </button>
                </TableHead>
                <TableHead className="hidden whitespace-nowrap md:table-cell md:w-[11%] md:min-w-[96px]" aria-sort={ariaSortFor("cpu")}>
                  <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("cpu")}>
                    {t("index.cpu")}
                    {sortKey === "cpu" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                  </button>
                </TableHead>
                <TableHead className="hidden whitespace-nowrap md:table-cell md:w-[11%] md:min-w-[96px]" aria-sort={ariaSortFor("memory")}>
                  <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("memory")}>
                    {t("index.memory")}
                    {sortKey === "memory" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                  </button>
                </TableHead>
                <TableHead className="hidden whitespace-nowrap lg:table-cell lg:w-[11%] lg:min-w-[96px]" aria-sort={ariaSortFor("disk")}>
                  <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("disk")}>
                    {t("index.disk")}
                    {sortKey === "disk" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                  </button>
                </TableHead>
                <TableHead className="hidden whitespace-nowrap xl:table-cell xl:w-[12%] xl:min-w-[120px]" aria-sort={ariaSortFor("net")}>
                  <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("net")}>
                    {t("index.network")}
                    {sortKey === "net" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                  </button>
                </TableHead>
                <TableHead className="hidden whitespace-nowrap xl:table-cell xl:w-[11%] xl:min-w-[112px]" aria-sort={ariaSortFor("version")}>
                  <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("version")}>
                    {t("index.version")}
                    {sortKey === "version" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                  </button>
                </TableHead>
                <TableHead className="hidden whitespace-nowrap lg:table-cell lg:w-[10%] lg:min-w-[104px]">
                  {t("index.status")}
                </TableHead>
                <TableHead className="w-[1%] whitespace-nowrap text-right last:pr-4">
                  {t("files.actions")}
                </TableHead>
              </TableRow>
            </TableHeader>
            {visibleDevices.length === 0 ? (
              <TableBody className="block md:table-row-group">
                <TableRow className="block md:table-row">
                  <TableCell colSpan={8} className="flex h-32 items-center justify-center text-center md:table-cell">
                    <div className="flex flex-col items-center gap-2 text-muted-foreground" role="status">
                      {devicesLoading && devices.length === 0 ? (
                        <>
                          <Icon name="Spinner" className="size-6 animate-spin motion-reduce:animate-none" />
                          <span className="text-sm">{t("common.loading")}</span>
                        </>
                      ) : (
                        <>
                          <Icon name={isFiltered ? "Search" : "Radio"} className="size-8 opacity-30" />
                          <span className="text-sm">
                            {devicesError
                              ? t("common.error")
                              : isFiltered
                                ? t("rail.noMatches")
                                : t("index.waitingDevices")}
                          </span>
                        </>
                      )}
                    </div>
                  </TableCell>
                </TableRow>
              </TableBody>
            ) : (
              <DeviceList {...listProps} grid={false} />
            )}
          </Table>
        )}
      </Card>

      {/* One-click install */}
      <InstallCard
        downloadItems={downloadItems}
        copiedId={copiedId}
        onCopy={copy}
        t={t}
      />

      {/* Connection hints */}
      <ConnectionHintsCard
        hasDevices={devices.length > 0}
        sshPort={cfg.sshPort}
        proxyAddr={cfg.proxyAddr}
        copiedId={copiedId}
        onCopy={copy}
        t={t}
      />

      <RegionDialog
        target={regionTarget}
        onClose={() => setRegionTarget(null)}
        onSaved={() => refreshDevices()}
      />

      <DeviceRenameDialog
        target={renameTarget}
        onClose={() => {
          setRenameTarget(null);
          if (reopenIdentities) {
            setReopenIdentities(false);
            setIdentitiesOpen(true);
          }
        }}
        onRenamed={handleDeviceRenamed}
      />

      <DeviceOfflineDialog
        target={offlineRequest?.target ?? null}
        initialMode={offlineRequest?.initialMode}
        onClose={() => {
          setOfflineRequest(null);
          if (reopenIdentities) {
            setReopenIdentities(false);
            setIdentitiesOpen(true);
          }
        }}
        onCompleted={handleDeviceOfflineCompleted}
      />

      <DeviceSwitchFlavorDialog
        target={switchFlavorTarget}
        latestReleaseTag={latestReleaseTag}
        onClose={() => setSwitchFlavorTarget(null)}
        onSwitched={handleDeviceSwitchedFlavor}
        onUpdateFirst={handleUpdateDevice}
      />

      <DeviceIdentitiesDialog
        open={identitiesOpen}
        onClose={() => setIdentitiesOpen(false)}
        onlineDevices={onlineDevicesByIdentity}
        refreshKey={identitiesRefreshKey}
        onSelectRename={(target) => {
          setIdentitiesOpen(false);
          setReopenIdentities(true);
          setRenameTarget(target);
        }}
        onSelectOffline={(target, initialMode) => {
          setIdentitiesOpen(false);
          setReopenIdentities(true);
          setOfflineRequest({ target, initialMode });
        }}
      />
    </div>
  );
}
