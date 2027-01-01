import type { ITheme } from "@xterm/xterm";

/* Theme-aware xterm colors (CSS vars → rgb via a probe element, since
 * xterm's color parser does not understand oklch/color-mix). Shared by the
 * Terminal page and the agent right-panel terminal tabs. */

let colorProbe: HTMLSpanElement | null = null;
let colorContext: CanvasRenderingContext2D | null = null;

const SENTINEL_COLOR = "#010203";

function resolveColor(value: string, fallback: string): string {
  if (!value) return fallback;
  const trimmed = value.trim();
  if (/^#([0-9a-f]{3}|[0-9a-f]{6}|[0-9a-f]{8})$/i.test(trimmed)) {
    return trimmed;
  }
  if (/^rgba?\(\s*\d+(?:\.\d+)?\s*,\s*\d+(?:\.\d+)?\s*,\s*\d+(?:\.\d+)?(?:\s*,\s*[\d.]+)?\s*\)$/i.test(trimmed)) {
    return trimmed;
  }
  if (!colorProbe) {
    colorProbe = document.createElement("span");
    colorProbe.style.display = "none";
    document.body.appendChild(colorProbe);
  }
  colorProbe.style.color = "";
  colorProbe.style.color = trimmed;
  if (!colorProbe.style.color) return fallback;
  const computed = getComputedStyle(colorProbe).color;
  if (/^rgba?\(\s*\d+(?:\.\d+)?\s*,\s*\d+(?:\.\d+)?\s*,\s*\d+(?:\.\d+)?(?:\s*,\s*[\d.]+)?\s*\)$/i.test(computed)) {
    return computed;
  }
  // CSSOM retains modern color spaces (oklch/oklab/color-mix). Rasterize into
  // an sRGB canvas so xterm receives rgba, with a sentinel guard so older
  // Android WebViews that ignore oklch in Canvas2D never collapse to black.
  colorContext ??= document.createElement("canvas").getContext("2d", {
    willReadFrequently: true,
  });
  if (!colorContext) return fallback;
  colorContext.clearRect(0, 0, 1, 1);
  colorContext.fillStyle = SENTINEL_COLOR;
  colorContext.fillStyle = computed;
  if (colorContext.fillStyle === SENTINEL_COLOR && computed !== "rgb(1, 2, 3)") {
    return fallback;
  }
  colorContext.fillRect(0, 0, 1, 1);
  const [red, green, blue, alpha] = colorContext.getImageData(0, 0, 1, 1).data;
  if (alpha === 0 && !trimmed.toLowerCase().includes("transparent")) {
    return fallback;
  }
  if (alpha === 255) {
    const hex = (n: number) => n.toString(16).padStart(2, "0");
    return `#${hex(red)}${hex(green)}${hex(blue)}`;
  }
  return `rgba(${red}, ${green}, ${blue}, ${Number((alpha / 255).toFixed(3))})`;
}

function cssVar(name: string): string {
  return getComputedStyle(document.documentElement)
    .getPropertyValue(name)
    .trim();
}

export function readTerminalFontFamily(): string {
  return cssVar("--font-terminal") ||
    '"JetBrainsMono Nerd Font Mono", "MesloLGS NF", "Symbols Nerd Font Mono", ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, "Liberation Mono", monospace';
}

export function readXtermTheme(): ITheme {
  const isLight = !document.documentElement.classList.contains("dark");
  const fallbackBg = isLight ? "#f8fafc" : "#0f1117";
  const fallbackFg = isLight ? "#0f172a" : "#e4e4e7";
  let background = resolveColor(cssVar("--sidebar"), fallbackBg);
  let foreground = resolveColor(cssVar("--foreground"), fallbackFg);
  if (background === foreground) {
    background = fallbackBg;
    foreground = fallbackFg;
  }
  const selection = resolveColor(cssVar("--muted"), "rgba(128,128,128,0.25)");
  const ansi = (i: number, fallback: string) =>
    resolveColor(cssVar(`--ansi-${i}`), fallback);
  return {
    background,
    foreground,
    cursor: foreground,
    cursorAccent: background,
    selectionBackground: selection,
    selectionInactiveBackground: selection,
    black: ansi(0, "#1a1d27"),
    red: ansi(1, "#f87171"),
    green: ansi(2, "#4ade80"),
    yellow: ansi(3, "#facc15"),
    blue: ansi(4, "#60a5fa"),
    magenta: ansi(5, "#c084fc"),
    cyan: ansi(6, "#22d3ee"),
    white: ansi(7, "#e4e4e7"),
    brightBlack: ansi(8, "#3f3f46"),
    brightRed: ansi(9, "#fca5a5"),
    brightGreen: ansi(10, "#86efac"),
    brightYellow: ansi(11, "#fde68a"),
    brightBlue: ansi(12, "#93c5fd"),
    brightMagenta: ansi(13, "#d8b4fe"),
    brightCyan: ansi(14, "#67e8f9"),
    brightWhite: ansi(15, "#f4f4f5"),
  };
}
