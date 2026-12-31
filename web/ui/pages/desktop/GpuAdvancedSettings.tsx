import type { SelectOption } from "../../lib/desktop-model";
import { Switch } from "../../components/switch";
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from "../../components/select";
import type { Settings } from "./settings";

interface GpuAdvancedSettingsProps {
  settings: Settings;
  gpuScaleOut: string;
  gpuFrameRateOut: string;
  gpuPointerOptions: SelectOption[];
  gpuKeyboardOptions: SelectOption[];
  updateSettings: (patch: Partial<Settings>) => void;
  updateGpuRangeLabels: () => void;
  saveGpuDesktopSettings: () => void;
  gpuSendConfig: () => void;
  t: (k: string) => string;
}

export function GpuAdvancedSettings({
  settings,
  gpuScaleOut,
  gpuFrameRateOut,
  gpuPointerOptions,
  gpuKeyboardOptions,
  updateSettings,
  updateGpuRangeLabels,
  saveGpuDesktopSettings,
  gpuSendConfig,
  t,
}: GpuAdvancedSettingsProps) {
  return (
    <div className="flex w-full flex-wrap items-center gap-x-3 gap-y-2 border-t border-border-seam pt-2">
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <Switch
          checked={settings.gpuEnableVideo}
          onCheckedChange={(v) => {
            updateSettings({ gpuEnableVideo: v });
            updateGpuRangeLabels();
            saveGpuDesktopSettings();
            gpuSendConfig();
          }}
        />
        <span>{t("desktop.gpu.video")}</span>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <Switch
          checked={settings.gpuLowLatency}
          onCheckedChange={(v) => {
            updateSettings({ gpuLowLatency: v });
            saveGpuDesktopSettings();
            gpuSendConfig();
          }}
        />
        <span>{t("desktop.gpu.lowLatency")}</span>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <Switch
          checked={settings.gpuStretch}
          onCheckedChange={(v) => {
            updateSettings({ gpuStretch: v });
            saveGpuDesktopSettings();
            gpuSendConfig();
          }}
        />
        <span>{t("desktop.gpu.stretch")}</span>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <Switch
          checked={settings.gpuEnableMouse}
          onCheckedChange={(v) => {
            updateSettings({ gpuEnableMouse: v });
            saveGpuDesktopSettings();
            gpuSendConfig();
          }}
        />
        <span>{t("desktop.gpu.mouse")}</span>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <Switch
          checked={settings.gpuEnablePen}
          onCheckedChange={(v) => {
            updateSettings({ gpuEnablePen: v });
            saveGpuDesktopSettings();
            gpuSendConfig();
          }}
        />
        <span>{t("desktop.gpu.pen")}</span>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <Switch
          checked={settings.gpuEnableTouch}
          onCheckedChange={(v) => {
            updateSettings({ gpuEnableTouch: v });
            saveGpuDesktopSettings();
            gpuSendConfig();
          }}
        />
        <span>{t("desktop.gpu.touch")}</span>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <span>{t("desktop.gpu.resolution")}</span>
        <input
          type="range"
          min={0}
          max={4}
          step={0.05}
          value={settings.gpuScale}
          onChange={(e) => {
            updateSettings({ gpuScale: e.target.value });
            updateGpuRangeLabels();
            saveGpuDesktopSettings();
          }}
          onPointerUp={gpuSendConfig}
          onKeyUp={gpuSendConfig}
          className="w-28 accent-primary"
        />
        <output className="min-w-10 text-foreground">{gpuScaleOut}</output>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <span>{t("desktop.gpu.frameRate")}</span>
        <input
          type="range"
          min={0}
          max={240}
          step={1}
          value={settings.gpuFrameRate}
          onChange={(e) => {
            updateSettings({ gpuFrameRate: e.target.value });
            updateGpuRangeLabels();
            saveGpuDesktopSettings();
          }}
          onPointerUp={gpuSendConfig}
          onKeyUp={gpuSendConfig}
          className="w-28 accent-primary"
        />
        <output className="min-w-8 text-foreground">{gpuFrameRateOut}</output>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <span>{t("desktop.gpu.pointerInput")}</span>
        <Select
          value={settings.gpuPointerBackend}
          onValueChange={(v) => {
            updateSettings({ gpuPointerBackend: v });
            saveGpuDesktopSettings();
            gpuSendConfig();
          }}
        >
          <SelectTrigger aria-label={t("desktop.gpu.pointerInput")} className="h-7 w-auto max-w-48 text-xs">
            <SelectValue />
          </SelectTrigger>
          <SelectContent>
            {gpuPointerOptions.map((o) => (
              <SelectItem key={o.value} value={o.value}>
                {o.label || (o.value === "auto" ? t("desktop.gpu.auto") : o.value)}
              </SelectItem>
            ))}
          </SelectContent>
        </Select>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <span>{t("desktop.gpu.keyboardInput")}</span>
        <Select
          value={settings.gpuKeyboardBackend}
          onValueChange={(v) => {
            updateSettings({ gpuKeyboardBackend: v });
            saveGpuDesktopSettings();
            gpuSendConfig();
          }}
        >
          <SelectTrigger aria-label={t("desktop.gpu.keyboardInput")} className="h-7 w-auto max-w-48 text-xs">
            <SelectValue />
          </SelectTrigger>
          <SelectContent>
            {gpuKeyboardOptions.map((o) => (
              <SelectItem key={o.value} value={o.value}>
                {o.label || (o.value === "auto" ? t("desktop.gpu.auto") : o.value)}
              </SelectItem>
            ))}
          </SelectContent>
        </Select>
      </label>
      <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
        <span>{t("desktop.gpu.minPressure")}</span>
        <input
          type="range"
          min={0}
          max={1}
          step={0.01}
          value={settings.gpuMinPressure}
          onChange={(e) => {
            updateSettings({ gpuMinPressure: e.target.value });
            saveGpuDesktopSettings();
          }}
          onPointerUp={gpuSendConfig}
          onKeyUp={gpuSendConfig}
          className="w-28 accent-primary"
        />
      </label>
    </div>
  );
}
