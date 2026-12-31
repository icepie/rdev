import {
  desktopStreamRates,
  goDesktopHardwareBackends,
} from "../../lib/desktop-media";
import {
  clampInt,
  type ClipCaps,
  type ConnMode,
  type DesktopSource,
  type SelectOption,
} from "../../lib/desktop-model";
import type { AirhandDisplayInfo } from "../../components/airhand-canvas";
import { DisclosureBody } from "../../components/disclosure-body";
import {
  DesktopScaleControl,
  DesktopSvgIcon,
  type DesktopScaleMode,
} from "../../components/desktop-scale-control";
import { cn } from "../../lib/utils";
import { Button } from "../../components/button";
import { Input } from "../../components/input";
import { Switch } from "../../components/switch";
import { Icon } from "../../components/icon";
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from "../../components/select";
import { formatSourceOptionLabel, type Settings } from "./settings";
import { GpuAdvancedSettings } from "./GpuAdvancedSettings";

interface DesktopSettingsPanelProps {
  open: boolean;
  connMode: ConnMode;
  isGpuDevice: boolean;
  settings: Settings;
  encoderBackends: string[] | undefined;
  sourceOptions: DesktopSource[];
  inputOptions: SelectOption[];
  inputDisabled: boolean;
  controlDisabled: boolean;
  scaleMode: DesktopScaleMode;
  isFullscreen: boolean;
  clipCaps: ClipCaps | null;
  clipStatus: string;
  /* Airhand settings */
  airhandDisplays: AirhandDisplayInfo[];
  airhandDisplay: string;
  airhandFps: number;
  airhandBitrateKbps: number;
  airhandAdaptive: boolean;
  onAirhandDisplayChange: (value: string) => void;
  onAirhandFpsChange: (value: number) => void;
  onAirhandBitrateChange: (value: number) => void;
  onAirhandAdaptiveChange: (value: boolean) => void;
  onAirhandKeyframe: () => void;
  /* GPU settings */
  gpuSourceNames: string[] | null;
  gpuEncoderOptions: SelectOption[];
  gpuPointerOptions: SelectOption[];
  gpuKeyboardOptions: SelectOption[];
  gpuScaleOut: string;
  gpuFrameRateOut: string;
  /* Handlers */
  updateSettings: (patch: Partial<Settings>) => void;
  saveDesktopSettings: () => void;
  saveGpuDesktopSettings: () => void;
  scheduleReconnectIfActive: () => void;
  onResetForcedFormat: () => void;
  gpuSend: (message: unknown) => void;
  gpuSendConfig: () => void;
  updateGpuRangeLabels: () => void;
  onControlChange: (checked: boolean) => void;
  onShowCursorChange: (checked: boolean) => void;
  onScaleModeChange: (next: DesktopScaleMode) => void;
  onSaveScreenshot: () => void;
  onToggleFullscreen: () => void;
  onStartClipboardSync: () => void;
  t: (k: string) => string;
}

export function DesktopSettingsPanel({
  open,
  connMode,
  isGpuDevice,
  settings,
  encoderBackends,
  sourceOptions,
  inputOptions,
  inputDisabled,
  controlDisabled,
  scaleMode,
  isFullscreen,
  clipCaps,
  clipStatus,
  airhandDisplays,
  airhandDisplay,
  airhandFps,
  airhandBitrateKbps,
  airhandAdaptive,
  onAirhandDisplayChange,
  onAirhandFpsChange,
  onAirhandBitrateChange,
  onAirhandAdaptiveChange,
  onAirhandKeyframe,
  gpuSourceNames,
  gpuEncoderOptions,
  gpuPointerOptions,
  gpuKeyboardOptions,
  gpuScaleOut,
  gpuFrameRateOut,
  updateSettings,
  saveDesktopSettings,
  saveGpuDesktopSettings,
  scheduleReconnectIfActive,
  onResetForcedFormat,
  gpuSend,
  gpuSendConfig,
  updateGpuRangeLabels,
  onControlChange,
  onShowCursorChange,
  onScaleModeChange,
  onSaveScreenshot,
  onToggleFullscreen,
  onStartClipboardSync,
  t,
}: DesktopSettingsPanelProps) {
  const hwBackends = goDesktopHardwareBackends(encoderBackends);
  const hwLabel =
    hwBackends.length > 0
      ? `${t("desktop.encoderH264HW")} (${hwBackends.join("/")})`
      : t("desktop.encoderH264HW");
  const hasWebCodecs = typeof VideoDecoder === "function";

  return (
    /* Settings remain mounted so toggling the panel never resets a connection. */
    <DisclosureBody open={open} forceMount className="shrink-0">
      <div className="flex max-h-[35dvh] flex-wrap items-center gap-x-3 gap-y-2 overflow-auto border-b border-border-seam bg-sidebar px-3 py-3 text-xs text-muted-foreground">
        {!isGpuDevice && (
          <>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.mode")}</span>
              <Select
                value={settings.mode}
                onValueChange={(v) => {
                  updateSettings({ mode: v });
                  saveDesktopSettings();
                  scheduleReconnectIfActive();
                }}
              >
                <SelectTrigger aria-label={t("desktop.mode")} className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  <SelectItem value="auto">{t("desktop.modeAuto")}</SelectItem>
                  <SelectItem value="manual">{t("desktop.modeManual")}</SelectItem>
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.source")}</span>
              <Select
                value={settings.source}
                onValueChange={(v) => {
                  updateSettings({ source: v });
                  saveDesktopSettings();
                  scheduleReconnectIfActive();
                }}
              >
                <SelectTrigger aria-label={t("desktop.source")} className="h-7 w-auto max-w-48 text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  {sourceOptions.map((s) => (
                    <SelectItem key={s.id} value={s.id}>
                      {formatSourceOptionLabel(s, t)}
                    </SelectItem>
                  ))}
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.encoder")}</span>
              <Select
                value={settings.encoderBackend}
                onValueChange={(v) => {
                  onResetForcedFormat();
                  updateSettings({ encoderBackend: v });
                  saveDesktopSettings();
                  scheduleReconnectIfActive();
                }}
              >
                <SelectTrigger aria-label={t("desktop.encoder")} className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  <SelectItem value="auto">{t("desktop.modeAuto")}</SelectItem>
                  <SelectItem value="hardware">{hwLabel}</SelectItem>
                  <SelectItem value="cpu">{t("desktop.encoderH264CPU")}</SelectItem>
                  <SelectItem value="mjpeg">{t("desktop.encoderMJPEG")}</SelectItem>
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.decoder")}</span>
              <Select
                value={settings.decoderMode}
                onValueChange={(v) => {
                  onResetForcedFormat();
                  updateSettings({ decoderMode: v });
                  saveDesktopSettings();
                  scheduleReconnectIfActive();
                }}
              >
                <SelectTrigger aria-label={t("desktop.decoder")} className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  <SelectItem value="auto">{t("desktop.modeAuto")}</SelectItem>
                  <SelectItem value="webcodecs-hw" disabled={!hasWebCodecs}>
                    {t("desktop.decoderWebCodecsHW")}
                  </SelectItem>
                  <SelectItem value="webcodecs-sw" disabled={!hasWebCodecs}>
                    {t("desktop.decoderWebCodecsSW")}
                  </SelectItem>
                  <SelectItem value="mjpeg">{t("desktop.decoderMJPEG")}</SelectItem>
                </SelectContent>
              </Select>
            </label>
            <div className="flex min-w-0 flex-wrap items-center gap-x-3 gap-y-2">
              <label className="inline-flex items-center gap-1 whitespace-nowrap">
                <span>{t("desktop.fps")}</span>
                <Input
                  type="number"
                  min={1}
                  max={240}
                  value={settings.fps}
                  onChange={(e) => updateSettings({ fps: e.target.value })}
                  onBlur={() => {
                    updateSettings({
                      fps: String(desktopStreamRates(settings.fps, settings.quality).fps),
                    });
                    saveDesktopSettings();
                    scheduleReconnectIfActive();
                  }}
                  className="h-7 w-16 px-2 text-xs"
                />
              </label>
              <label className="inline-flex items-center gap-1 whitespace-nowrap">
                <span>{t("desktop.quality")}</span>
                <Input
                  type="number"
                  min={1}
                  max={100}
                  value={settings.quality}
                  onChange={(e) => updateSettings({ quality: e.target.value })}
                  onBlur={() => {
                    updateSettings({
                      quality: String(desktopStreamRates(settings.fps, settings.quality).quality),
                    });
                    saveDesktopSettings();
                    scheduleReconnectIfActive();
                  }}
                  className="h-7 w-16 px-2 text-xs"
                />
              </label>
              <fieldset
                disabled={settings.mode !== "manual"}
                aria-label={t("desktop.modeManual")}
                className={cn(
                  "flex min-w-0 flex-wrap items-center gap-x-3 gap-y-2",
                  settings.mode !== "manual" && "opacity-45",
                )}
              >
                <label className="inline-flex items-center gap-1 whitespace-nowrap">
                  <span>{t("desktop.maxWidth")}</span>
                  <Input
                    type="number"
                    min={0}
                    max={15360}
                    placeholder="0"
                    value={settings.maxWidth}
                    onChange={(e) => updateSettings({ maxWidth: e.target.value })}
                    onBlur={() => {
                      updateSettings({
                        maxWidth: String(clampInt(settings.maxWidth, 0, 15360, 0)),
                      });
                      saveDesktopSettings();
                      scheduleReconnectIfActive();
                    }}
                    className="h-7 w-20 px-2 text-xs"
                  />
                </label>
                <label className="inline-flex items-center gap-1 whitespace-nowrap">
                  <span>{t("desktop.maxHeight")}</span>
                  <Input
                    type="number"
                    min={0}
                    max={8640}
                    placeholder="0"
                    value={settings.maxHeight}
                    onChange={(e) => updateSettings({ maxHeight: e.target.value })}
                    onBlur={() => {
                      updateSettings({
                        maxHeight: String(clampInt(settings.maxHeight, 0, 8640, 0)),
                      });
                      saveDesktopSettings();
                      scheduleReconnectIfActive();
                    }}
                    className="h-7 w-20 px-2 text-xs"
                  />
                </label>
              </fieldset>
            </div>
          </>
        )}

        {connMode === "airhand" && (
          <>
            {airhandDisplays.length > 0 && (
              <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
                <span>{t("desktop.source")}</span>
                <Select value={airhandDisplay} onValueChange={onAirhandDisplayChange}>
                  <SelectTrigger aria-label={t("desktop.source")} className="h-7 w-auto max-w-48 text-xs">
                    <SelectValue />
                  </SelectTrigger>
                  <SelectContent>
                    {airhandDisplays.map((d) => (
                      <SelectItem key={d.id} value={d.id}>
                        {d.label || d.id}
                      </SelectItem>
                    ))}
                  </SelectContent>
                </Select>
              </label>
            )}
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>帧率</span>
              <Select
                value={String(airhandFps)}
                onValueChange={(v) => onAirhandFpsChange(Number(v))}
              >
                <SelectTrigger aria-label="Airhand FPS" className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  <SelectItem value="30">30 FPS</SelectItem>
                  <SelectItem value="60">60 FPS</SelectItem>
                  <SelectItem value="120">120 FPS</SelectItem>
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>码率</span>
              <Select
                value={String(airhandBitrateKbps)}
                onValueChange={(v) => onAirhandBitrateChange(Number(v))}
              >
                <SelectTrigger aria-label="Airhand Bitrate" className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  <SelectItem value="2000">2 Mbps</SelectItem>
                  <SelectItem value="4000">4 Mbps</SelectItem>
                  <SelectItem value="8000">8 Mbps</SelectItem>
                  <SelectItem value="12000">12 Mbps</SelectItem>
                  <SelectItem value="20000">20 Mbps</SelectItem>
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <Switch checked={airhandAdaptive} onCheckedChange={onAirhandAdaptiveChange} />
              <span>自适应码率</span>
            </label>
            <Button
              size="sm"
              variant="outline"
              className="h-7 gap-1 text-xs"
              onClick={onAirhandKeyframe}
            >
              <Icon name="RefreshCw" className="size-3" />
              <span>刷新关键帧</span>
            </Button>
          </>
        )}

        {isGpuDevice && connMode !== "airhand" && (
          <>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.source")}</span>
              <Select
                value={settings.gpuSource}
                onValueChange={(v) => {
                  updateSettings({ gpuSource: v });
                  gpuSendConfig();
                }}
              >
                <SelectTrigger aria-label={t("desktop.source")} className="h-7 w-auto max-w-48 text-xs">
                  <SelectValue placeholder={t("desktop.gpu.loadingSources")} />
                </SelectTrigger>
                <SelectContent>
                  {gpuSourceNames === null ? (
                    <SelectItem value="__loading" disabled>
                      {t("desktop.gpu.loadingSources")}
                    </SelectItem>
                  ) : gpuSourceNames.length === 0 ? (
                    <SelectItem value="__none" disabled>
                      {t("desktop.gpu.noSourcesOption")}
                    </SelectItem>
                  ) : (
                    gpuSourceNames.map((name, index) => (
                      <SelectItem key={index} value={String(index)}>
                        {name}
                      </SelectItem>
                    ))
                  )}
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.gpu.video")}</span>
              <Select
                value={settings.gpuEncoder}
                onValueChange={(v) => {
                  updateSettings({ gpuEncoder: v });
                  gpuSendConfig();
                }}
              >
                <SelectTrigger aria-label={t("desktop.gpu.video")} className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  {gpuEncoderOptions.map((o) => (
                    <SelectItem key={o.value} value={o.value}>
                      {o.label || (o.value === "auto" ? t("desktop.gpu.auto") : o.value)}
                    </SelectItem>
                  ))}
                </SelectContent>
              </Select>
            </label>
            <Button
              size="sm"
              variant="outline"
              className="h-7 text-xs"
              onClick={() => gpuSend("GetCapturableList")}
            >
              {t("desktop.gpu.refreshSources")}
            </Button>
            <Button
              size="sm"
              variant="outline"
              className="h-7 text-xs"
              aria-expanded={settings.gpuAdvancedOpen}
              onClick={() => {
                updateSettings({ gpuAdvancedOpen: !settings.gpuAdvancedOpen });
                saveGpuDesktopSettings();
              }}
            >
              {t("desktop.gpu.advanced")}
            </Button>
          </>
        )}

        <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
          <Switch
            checked={settings.control}
            disabled={controlDisabled}
            onCheckedChange={onControlChange}
          />
          <span>{t("desktop.control")}</span>
        </label>
        <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
          <Switch checked={settings.showCursor} onCheckedChange={onShowCursorChange} />
          <span>{t("desktop.showCursor")}</span>
        </label>
        <label
          className="inline-flex items-center gap-1.5 whitespace-nowrap"
          title={t("desktop.pointerLockHint")}
        >
          <Switch
            checked={settings.pointerLock}
            onCheckedChange={(checked) => {
              updateSettings({ pointerLock: checked, ...(checked ? { globalMouse: false } : {}) });
              saveDesktopSettings();
            }}
          />
          <span>{t("desktop.pointerLock")}</span>
        </label>
        <label
          className="inline-flex items-center gap-1.5 whitespace-nowrap"
          title={t("desktop.globalMouseHint")}
        >
          <Switch
            checked={settings.globalMouse}
            onCheckedChange={(checked) => {
              updateSettings({ globalMouse: checked, ...(checked ? { pointerLock: false } : {}) });
              saveDesktopSettings();
            }}
          />
          <span>{t("desktop.globalMouse")}</span>
        </label>

        {!isGpuDevice && (
          <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
            <span>{t("desktop.inputBackend")}</span>
            <Select
              value={settings.inputBackend}
              disabled={inputDisabled}
              onValueChange={(v) => {
                updateSettings({ inputBackend: v });
                saveDesktopSettings();
                scheduleReconnectIfActive();
              }}
            >
              <SelectTrigger aria-label={t("desktop.inputBackend")} className="h-7 w-auto max-w-48 text-xs">
                <SelectValue />
              </SelectTrigger>
              <SelectContent>
                {inputOptions.map((o) => (
                  <SelectItem key={o.value} value={o.value}>
                    {o.label || (o.value === "auto" ? t("desktop.inputAuto") : o.value)}
                  </SelectItem>
                ))}
              </SelectContent>
            </Select>
          </label>
        )}

        <DesktopScaleControl mode={scaleMode} onChange={onScaleModeChange} />

        <Button size="sm" variant="outline" className="h-7 gap-1 text-xs" onClick={onSaveScreenshot}>
          <DesktopSvgIcon name="camera" size={13} />
          <span>{t("desktop.screenshot")}</span>
        </Button>
        <Button size="sm" variant="outline" className="h-7 gap-1 text-xs" onClick={onToggleFullscreen}>
          <DesktopSvgIcon name={isFullscreen ? "minimize" : "maximize"} size={13} />
          <span>{t("desktop.fullscreen")}</span>
        </Button>

        <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
          <span>{t("desktop.clipboardSync")}</span>
          <Select
            value={settings.clipboardMode}
            disabled={!clipCaps}
            onValueChange={(v) => {
              updateSettings({ clipboardMode: v });
              saveDesktopSettings();
              onStartClipboardSync();
            }}
          >
            <SelectTrigger aria-label={t("desktop.clipboardSync")} className="h-7 w-auto max-w-48 text-xs">
              <SelectValue />
            </SelectTrigger>
            <SelectContent>
              <SelectItem value="off">{t("desktop.clipboardOff")}</SelectItem>
              <SelectItem value="remote-to-local">{t("desktop.clipboardRemoteToLocal")}</SelectItem>
              <SelectItem value="local-to-remote">{t("desktop.clipboardLocalToRemote")}</SelectItem>
              <SelectItem value="bidirectional">{t("desktop.clipboardBidirectional")}</SelectItem>
            </SelectContent>
          </Select>
        </label>
        {clipStatus && (
          <span className="text-xs text-muted-foreground" aria-live="polite">
            {clipStatus}
          </span>
        )}

        {isGpuDevice && settings.gpuAdvancedOpen && (
          <GpuAdvancedSettings
            settings={settings}
            gpuScaleOut={gpuScaleOut}
            gpuFrameRateOut={gpuFrameRateOut}
            gpuPointerOptions={gpuPointerOptions}
            gpuKeyboardOptions={gpuKeyboardOptions}
            updateSettings={updateSettings}
            updateGpuRangeLabels={updateGpuRangeLabels}
            saveGpuDesktopSettings={saveGpuDesktopSettings}
            gpuSendConfig={gpuSendConfig}
            t={t}
          />
        )}
      </div>
    </DisclosureBody>
  );
}
