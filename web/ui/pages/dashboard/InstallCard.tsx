import { useCallback, useEffect, useMemo, useState } from "react";
import { legacyWindowsBootstrap } from "../../lib/windows-bootstrap";
import {
  buildRDevSchemeURL,
  detectVisitorPlatform,
  pickRecommendedDownload,
  type ClientDownloadItem,
} from "../../lib/client-downloads";
import { cn } from "../../lib/utils";
import { Button } from "../../components/button";
import { Input } from "../../components/input";
import { Card, CardContent, CardHeader, CardTitle } from "../../components/card";
import { Tabs, TabsContent, TabsList, TabsTrigger } from "../../components/tabs";
import { Icon } from "../../components/icon";
import { OsIcon } from "../../components/os-icon";
import { CodeBlock } from "../../components/code-block";
import { Switch } from "../../components/switch";
import {
  buildServerList,
  H,
  HTTP,
  randomPassword,
  type ClientFlavor,
  type ServerConfig,
} from "./helpers";

/* ── Copy buttons with transient check feedback ── */

function CopyButton({
  id,
  text,
  label,
  copiedLabel,
  copiedId,
  onCopy,
}: {
  id: string;
  text: string;
  label: string;
  copiedLabel: string;
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
}) {
  const ok = copiedId === id;
  return (
    <Button
      variant="outline"
      size="sm"
      className={cn("shrink-0", ok && "border-success text-success-foreground")}
      aria-label={ok ? copiedLabel : label}
      onClick={() => onCopy(id, text)}
    >
      <span className="inline-grid items-center justify-items-center">
        <span className={cn("col-start-1 row-start-1", ok && "invisible")}>{label}</span>
        {ok && <Icon name="Check" className="col-start-1 row-start-1" />}
      </span>
    </Button>
  );
}

function CmdGroup({
  label,
  icon,
  cmd,
  cmdId,
  copiedId,
  onCopy,
  onCopyRandom,
  t,
  className,
}: {
  label: string;
  icon?: string;
  cmd: string;
  cmdId: string;
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
  onCopyRandom?: (id: string, text: string) => void;
  t: (k: string) => string;
  className?: string;
}) {
  return (
    <div className={cn("min-w-0", className)}>
      <div className="mb-1.5 flex items-center gap-1.5 text-xs text-muted-foreground">
        {icon && <Icon name={icon} className="size-3.5" />}
        <span>{label}</span>
      </div>
      <div className="flex flex-col gap-2 sm:flex-row sm:items-center">
        <CodeBlock className="min-w-0 flex-1">{cmd}</CodeBlock>
        <div className="flex shrink-0 flex-wrap gap-2">
          <CopyButton
            id={cmdId}
            text={cmd}
            label={t("common.copy")}
            copiedLabel={t("common.copied")}
            copiedId={copiedId}
            onCopy={onCopy}
          />
          {onCopyRandom && (
            <CopyButton
              id={cmdId + ":rp"}
              text={cmd}
              label={t("index.copyRandomPassword")}
              copiedLabel={t("common.copied")}
              copiedId={copiedId}
              onCopy={onCopyRandom}
            />
          )}
        </div>
      </div>
    </div>
  );
}

interface InstallCardProps {
  cfg: Required<ServerConfig>;
  serverConnectHint: string;
  downloadItems: ClientDownloadItem[];
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
  t: (k: string, vars?: Record<string, string | number>) => string;
}

export function InstallCard({
  cfg,
  serverConnectHint,
  downloadItems,
  copiedId,
  onCopy,
  t,
}: InstallCardProps) {
  const [flavor, setFlavor] = useState<ClientFlavor>("go");
  const [serverOnly, setServerOnly] = useState(false);
  const [installTab, setInstallTab] = useState("desktop");
  const [schemeId, setSchemeId] = useState("");
  const [schemePassword, setSchemePassword] = useState("");
  const [showAllDownloads, setShowAllDownloads] = useState(false);
  const [androidTrying, setAndroidTrying] = useState(false);
  const visitorPlatform = useMemo(() => detectVisitorPlatform(), []);

  useEffect(() => {
    if (!androidTrying) return;
    const timer = window.setTimeout(() => setAndroidTrying(false), 8000);
    return () => window.clearTimeout(timer);
  }, [androidTrying]);

  const pwPlaceholder = t("index.passwordPlaceholder");
  const clientArg =
    (flavor === "go" ? "" : " --client " + flavor) +
    (serverOnly ? " --server-only" : "");
  const clientPSArg =
    (flavor === "go" ? "" : " -Client " + flavor) +
    (serverOnly ? " -ServerOnly" : "");

  const cmds = useMemo(() => {
    return {
      curl: `curl -sL '${HTTP}${H}/run.sh' | sh -s -- -p '${pwPlaceholder}'${clientArg}`,
      wget: `wget -qO- '${HTTP}${H}/run.sh' | sh -s -- -p '${pwPlaceholder}'${clientArg}`,
      openSh: `curl -sL '${HTTP}${H}/run.sh' | sh${clientArg ? " -s --" + clientArg : ""}`,
      ps: `powershell -Command "iwr -useb '${HTTP}${H}/run.ps1' | iex; RDev -Password '${pwPlaceholder}'${clientPSArg}"`,
      psOpen: `powershell -Command "iwr -useb '${HTTP}${H}/run.ps1' | iex; RDev${clientPSArg}"`,
      w7Path: `%SystemRoot%\\system32\\WindowsPowerShell\\v1.0\\powershell.exe`,
      w7Pw: `${legacyWindowsBootstrap(`${HTTP}${H}/run.ps1`)}; RDev -Password '${pwPlaceholder}'${clientPSArg}`,
      w7Open: `${legacyWindowsBootstrap(`${HTTP}${H}/run.ps1`)}; RDev${clientPSArg}`,
    };
  }, [pwPlaceholder, clientArg, clientPSArg]);

  const copyRandom = useCallback(
    (id: string, cmd: string) => {
      onCopy(id, cmd.replaceAll(pwPlaceholder, randomPassword()));
    },
    [onCopy, pwPlaceholder],
  );

  const flavorTags: { value: ClientFlavor; key: string }[] = [
    { value: "go", key: "index.clientCompat" },
    { value: "rs", key: "index.clientPerf" },
    { value: "nx", key: "index.clientNative" },
  ];

  const cmdProps = { copiedId, onCopy, onCopyRandom: copyRandom, t };

  const connectTarget = serverConnectHint || buildServerList(cfg);
  const schemeURL = buildRDevSchemeURL({
    server: connectTarget,
    id: schemeId,
    password: schemePassword,
    auto: true,
  });
  const recommended = pickRecommendedDownload(downloadItems, visitorPlatform, flavor);
  const hrefFor = (item: ClientDownloadItem) =>
    serverOnly ? item.proxyUrl : item.directUrl;

  return (
    <Card className="min-w-0 overflow-hidden">
      <CardHeader className="flex-row flex-wrap items-center justify-between gap-3 space-y-0 border-b border-border-seam px-4 py-3">
        <CardTitle className="flex items-center gap-2 text-sm font-semibold">
          <Icon name="Rocket" className="size-4 text-muted-foreground" />
          {t("index.installTitle")}
        </CardTitle>
        {installTab !== "android" && (
          <div className="flex flex-wrap items-center gap-3" role="group" aria-label={t("index.installTitle")}>
            <label
              className="flex cursor-pointer items-center gap-2 text-xs text-muted-foreground max-md:pointer-coarse:min-h-10"
              title={t("index.serverOnlyHint")}
            >
              <Switch
                checked={serverOnly}
                onCheckedChange={setServerOnly}
                aria-label={t("index.serverOnly")}
              />
              <span>{t("index.serverOnly")}</span>
            </label>
            <div className="flex flex-wrap gap-1.5">
              {flavorTags.map((f) => (
                <button
                  key={f.value}
                  type="button"
                  onClick={() => setFlavor(f.value)}
                  aria-pressed={flavor === f.value}
                  className={cn(
                    "cursor-pointer rounded-full border px-3 py-1 text-xs transition-colors focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring max-md:pointer-coarse:min-h-10 max-md:pointer-coarse:px-3.5",
                    flavor === f.value
                      ? "border-timeline-accent/50 bg-timeline-accent/10 text-timeline-accent"
                      : "border-border text-muted-foreground hover:text-foreground",
                  )}
                >
                  {t(f.key)}
                </button>
              ))}
            </div>
          </div>
        )}
      </CardHeader>
      <CardContent className="pt-4">
        {installTab !== "android" && serverOnly && (
          <p className="mb-3 text-xs text-muted-foreground">
            {t("index.serverOnlyHint")}
          </p>
        )}
        <Tabs value={installTab} onValueChange={setInstallTab}>
          <TabsList className="max-w-full justify-start overflow-x-auto [&>button]:shrink-0">
            <TabsTrigger value="desktop" className="gap-1.5">
              <Icon name="Monitor" className="size-3.5" />
              {t("index.tabDesktop")}
            </TabsTrigger>
            <TabsTrigger value="linux" className="gap-1.5">
              <OsIcon os="linux" />
              <OsIcon os="macos" />
              {t("index.tabLinux")}
            </TabsTrigger>
            <TabsTrigger value="win" className="gap-1.5">
              <OsIcon os="windows" />
              {t("index.tabWindows")}
            </TabsTrigger>
            <TabsTrigger value="win7" className="gap-1.5">
              <OsIcon os="windows" />
              {t("index.tabWinLegacy")}
            </TabsTrigger>
            <TabsTrigger value="android" className="gap-1.5">
              <OsIcon os="android" />
              {t("index.tabAndroid")}
            </TabsTrigger>
          </TabsList>

          <TabsContent value="desktop" className="pt-3">
            <div className="grid grid-cols-1 gap-4 xl:grid-cols-2">
              <div className="flex flex-col gap-3 rounded-lg border border-border bg-muted/20 p-4">
                <div>
                  <div className="flex items-center gap-2 text-sm font-medium">
                    <Icon name="ExternalLink" className="size-4 text-timeline-accent" />
                    <span>{t("index.desktopSchemeTitle")}</span>
                  </div>
                  <p className="mt-1 text-xs text-muted-foreground">
                    {t("index.desktopSchemeDesc")}
                  </p>
                </div>
                <div className="grid grid-cols-1 gap-2 sm:grid-cols-2">
                  <Input
                    value={schemeId}
                    onChange={(e) => setSchemeId(e.target.value)}
                    placeholder={t("index.desktopSchemeIdPlaceholder")}
                    className="h-8 text-xs"
                  />
                  <div className="flex gap-1.5">
                    <Input
                      value={schemePassword}
                      onChange={(e) => setSchemePassword(e.target.value)}
                      placeholder={t("index.desktopSchemePwPlaceholder")}
                      className="h-8 text-xs"
                    />
                    <Button
                      type="button"
                      variant="outline"
                      size="sm"
                      className="h-8 shrink-0 px-2 text-xs"
                      onClick={() => setSchemePassword(randomPassword())}
                    >
                      {t("index.desktopSchemeRandomPw")}
                    </Button>
                  </div>
                </div>
                <div className="flex flex-wrap items-center gap-2">
                  <Button
                    type="button"
                    size="sm"
                    className="gap-1.5"
                    onClick={() => {
                      window.location.href = schemeURL;
                    }}
                  >
                    <Icon name="Rocket" className="size-3.5" />
                    {t("index.desktopSchemeOpen")}
                  </Button>
                  <Button
                    type="button"
                    variant="outline"
                    size="sm"
                    className="gap-1.5"
                    onClick={() => onCopy("scheme-url", schemeURL)}
                  >
                    <Icon
                      name={copiedId === "scheme-url" ? "Check" : "Copy"}
                      className="size-3.5"
                    />
                    {t("index.desktopSchemeCopy")}
                  </Button>
                </div>
                <p className="text-[11px] text-muted-foreground">
                  {t("index.desktopSchemeHint")}
                </p>
              </div>

              <div className="flex flex-col gap-3 rounded-lg border border-border bg-muted/20 p-4">
                <div className="flex items-center justify-between gap-2">
                  <div className="flex items-center gap-2 text-sm font-medium">
                    <Icon name="Download" className="size-4 text-timeline-accent" />
                    <span>{t("index.desktopDownloadTitle")}</span>
                  </div>
                  <Button
                    type="button"
                    variant="ghost"
                    size="sm"
                    className="h-7 px-2 text-xs text-muted-foreground"
                    onClick={() => setShowAllDownloads((v) => !v)}
                  >
                    {showAllDownloads
                      ? t("index.desktopDownloadHideAll")
                      : t("index.desktopDownloadAll")}
                  </Button>
                </div>
                {recommended && (
                  <div className="flex flex-wrap items-center justify-between gap-2 rounded-md border border-timeline-accent/35 bg-timeline-accent/5 px-3 py-2.5">
                    <div className="min-w-0">
                      <div className="text-[11px] font-medium text-timeline-accent">
                        {t("index.desktopDownloadRecommended")}
                      </div>
                      <div className="truncate text-sm font-medium">
                        {recommended.label}
                      </div>
                    </div>
                    <Button
                      type="button"
                      size="sm"
                      variant="outline"
                      className="shrink-0 gap-1.5 border-timeline-accent/40 bg-timeline-accent/10 text-timeline-accent hover:bg-timeline-accent/20"
                      onClick={() => {
                        location.href = hrefFor(recommended);
                      }}
                    >
                      <Icon name="Download" className="size-3.5" />
                      <span>{recommended.asset}</span>
                    </Button>
                  </div>
                )}
                {showAllDownloads && (
                  <div className="grid grid-cols-1 gap-1.5 sm:grid-cols-2">
                    {downloadItems.map((item) => (
                      <a
                        key={item.id}
                        href={hrefFor(item)}
                        className="flex items-center justify-between gap-2 rounded-md border border-border bg-background/60 px-2.5 py-1.5 text-xs transition-colors hover:border-timeline-accent/40 hover:bg-muted/40"
                      >
                        <span className="truncate font-medium">{item.label}</span>
                        <Icon
                          name="Download"
                          className="size-3.5 shrink-0 text-muted-foreground"
                        />
                      </a>
                    ))}
                  </div>
                )}
              </div>
            </div>
          </TabsContent>

          <TabsContent value="linux" className="pt-3">
            <div className="grid grid-cols-1 gap-4 xl:grid-cols-2">
              <CmdGroup
                label={t("index.curlLabel", { password: pwPlaceholder })}
                icon="Package"
                cmd={cmds.curl}
                cmdId="curl"
                {...cmdProps}
              />
              <CmdGroup
                label={t("index.wgetLabel")}
                cmd={cmds.wget}
                cmdId="wget"
                {...cmdProps}
              />
              <CmdGroup
                label={t("index.openMode")}
                icon="LockOpen"
                cmd={cmds.openSh}
                cmdId="openSh"
                copiedId={copiedId}
                onCopy={onCopy}
                t={t}
              />
            </div>
          </TabsContent>

          <TabsContent value="win" className="pt-3">
            <div className="grid grid-cols-1 gap-4 xl:grid-cols-2">
              <CmdGroup
                label={t("index.psLabel", { password: pwPlaceholder })}
                icon="Package"
                cmd={cmds.ps}
                cmdId="ps"
                {...cmdProps}
              />
              <CmdGroup
                label={t("index.openMode")}
                icon="LockOpen"
                cmd={cmds.psOpen}
                cmdId="psOpen"
                copiedId={copiedId}
                onCopy={onCopy}
                t={t}
              />
            </div>
          </TabsContent>

          <TabsContent value="win7" className="pt-3">
            <p className="mb-3 text-xs text-muted-foreground">{t("index.win7TLSHint")}</p>
            <div className="grid grid-cols-1 gap-4 xl:grid-cols-2">
              <CmdGroup
                label={t("index.win7Step1")}
                cmd={cmds.w7Path}
                cmdId="w7Path"
                copiedId={copiedId}
                onCopy={onCopy}
                t={t}
              />
              <CmdGroup
                label={t("index.openMode")}
                icon="LockOpen"
                cmd={cmds.w7Open}
                cmdId="w7Open"
                copiedId={copiedId}
                onCopy={onCopy}
                t={t}
              />
              <CmdGroup
                label={t("index.win7Step2", { password: pwPlaceholder })}
                cmd={cmds.w7Pw}
                cmdId="w7Pw"
                className="xl:col-span-2"
                {...cmdProps}
              />
            </div>
          </TabsContent>

          <TabsContent value="android" className="pt-2">
            <div className="mb-1.5 flex items-center gap-1.5 text-xs text-muted-foreground">
              <Icon name="Download" className="size-3.5" />
              <span>{t("index.androidDownloadLabel")}</span>
            </div>
            <div>
              <Button
                variant="outline"
                size="sm"
                className="border-timeline-accent/40 bg-timeline-accent/10 text-timeline-accent hover:bg-timeline-accent/20"
                onClick={() => {
                  setAndroidTrying(true);
                  location.href =
                    "/download-release-proxy?asset=" +
                    encodeURIComponent("rdev-android-apk-debug.apk") +
                    "&tag=latest";
                }}
              >
                {t("index.androidDownloadApk")}
              </Button>
            </div>
            <div className="mt-2 text-xs text-muted-foreground">
              {androidTrying
                ? t("index.androidDownloadTrying")
                : t("index.androidDownloadNote")}
            </div>
          </TabsContent>
        </Tabs>
      </CardContent>
    </Card>
  );
}
