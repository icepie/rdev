import { desktopStreamRates } from "../../lib/desktop-media";
import {
  clampInt,
  inputBackendLabel,
  loadDesktopSettings,
  persistDesktopSettings,
  persistGpuDesktopSettings,
  sourceLabel,
  type DesktopCaps,
  type DesktopSettingsBase,
  type DesktopSource,
  type InputOption,
  type SelectOption,
} from "../../lib/desktop-model";

export const P = "rdevDesktop.";
export const GP = "rdevGpuDesktop.";
export const EMPTY_PARAMS = new URLSearchParams();

export type DesktopProtocol = "auto" | "airhand" | "gpu";

export interface Settings extends DesktopSettingsBase {
  mode: string;
  maxWidth: string;
  maxHeight: string;
  gpuAdvancedOpen: boolean;
}

export function loadSettings(): Settings {
  const mode = localStorage.getItem(P + "mode");
  const rates = desktopStreamRates(
    localStorage.getItem(P + "fps"),
    localStorage.getItem(P + "quality"),
  );
  return {
    ...loadDesktopSettings(P, GP),
    mode: mode === "auto" || mode === "manual" ? mode : "auto",
    fps: String(rates.fps),
    quality: String(rates.quality),
    maxWidth: localStorage.getItem(P + "width") ?? "0",
    maxHeight: localStorage.getItem(P + "height") ?? "0",
    gpuAdvancedOpen: localStorage.getItem(GP + "advanced") === "true",
  };
}

export function saveDesktopSettingsToStorage(deviceId: string, s: Settings): void {
  if (deviceId) localStorage.setItem(P + "device", deviceId);
  localStorage.setItem(P + "mode", s.mode);
  persistDesktopSettings(P, s);
  const rates = desktopStreamRates(s.fps, s.quality);
  localStorage.setItem(P + "fps", String(rates.fps));
  localStorage.setItem(P + "quality", String(rates.quality));
  localStorage.setItem(P + "width", String(clampInt(s.maxWidth, 0, 15360, 0)));
  localStorage.setItem(P + "height", String(clampInt(s.maxHeight, 0, 8640, 0)));
}

export function saveGpuDesktopSettingsToStorage(s: Settings): void {
  persistGpuDesktopSettings(GP, s);
  localStorage.setItem(GP + "advanced", String(s.gpuAdvancedOpen));
}

export function decodeDesktopImage(blob: Blob): Promise<HTMLImageElement> {
  const { promise, resolve, reject } = Promise.withResolvers<HTMLImageElement>();
  const url = URL.createObjectURL(blob);
  const img = new Image();
  img.onload = () => {
    URL.revokeObjectURL(url);
    resolve(img);
  };
  img.onerror = () => {
    URL.revokeObjectURL(url);
    reject(new Error("image decode failed"));
  };
  img.src = url;
  return promise;
}

export function buildInputBackendOptions(
  desktop: DesktopCaps,
  t: (k: string) => string,
): { options: SelectOption[]; disabled: boolean; value: string } {
  const backends: (InputOption | string)[] =
    desktop.inputOptions && desktop.inputOptions.length
      ? desktop.inputOptions
      : (desktop.inputBackends || []).map((b) => ({ id: b }));
  const saved = localStorage.getItem(P + "inputBackend") || "auto";
  const automatic = backends[0] ? inputBackendLabel(backends[0]) : "";
  const options: SelectOption[] = [
    {
      value: "auto",
      label: automatic
        ? `${t("desktop.inputAuto")} · ${automatic}`
        : t("desktop.inputAuto"),
    },
  ]
    .concat(
      backends.map((b) => ({
        value: (typeof b === "string" ? b : b.id) || "",
        label: inputBackendLabel(b),
      })),
    )
    .filter((o) => o.value);
  const value = options.some((o) => o.value === saved) ? saved : "auto";
  return { options, disabled: backends.length === 0, value };
}

export function withAutoSelectOptions(
  options: SelectOption[] | undefined,
  current: string,
  autoLabel: string,
): { list: SelectOption[]; value: string } {
  const list = (options || []).filter((o) => o && o.value && o.value !== "auto");
  const withAuto: SelectOption[] = [{ value: "auto", label: autoLabel }, ...list];
  const value = withAuto.some((o) => o.value === current) ? current : "auto";
  return { list: withAuto, value };
}

export function formatSourceOptionLabel(
  s: DesktopSource,
  t: (k: string) => string,
): string {
  return (
    s.label ||
    (s.id === "auto"
      ? t("desktop.sourceAuto")
      : s.id === "screen:all"
        ? t("desktop.sourceAll")
        : sourceLabel(s))
  );
}
