import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuTrigger,
} from "./dropdown-menu";
import { Icon } from "./icon";
import { useI18n } from "../lib/i18n";
import { cn } from "../lib/utils";

/** Remmina-style scaling modes for remote desktop viewports. */
export type DesktopScaleMode = "fit" | "fill" | "actual";

export const DESKTOP_SCALE_OPTIONS: ReadonlyArray<{
  mode: DesktopScaleMode;
  label: string;
  shortLabel: string;
  hint: string;
}> = [
  { mode: "fit", label: "等比缩放", shortLabel: "等比缩放", hint: "保持画面比例自动缩放铺满窗口" },
  { mode: "fill", label: "拉伸铺满", shortLabel: "拉伸铺满", hint: "拉伸填充整个显示区域（无黑边）" },
  { mode: "actual", label: "原始 1:1", shortLabel: "1:1 原始", hint: "按远程原生像素 1:1 显示，超出可滚动" },
];

export function formatDesktopScale(mode: DesktopScaleMode): string {
  return DESKTOP_SCALE_OPTIONS.find((o) => o.mode === mode)?.shortLabel ?? "等比缩放";
}

export function DesktopSvgIcon({
  name,
  size = 14,
  className,
}: {
  name: "scale" | "maximize" | "minimize" | "volumeOn" | "volumeOff" | "camera" | "power";
  size?: number;
  className?: string;
}) {
  const common = {
    width: size,
    height: size,
    viewBox: "0 0 16 16",
    fill: "none",
    stroke: "currentColor",
    strokeWidth: 1.5,
    strokeLinecap: "round" as const,
    strokeLinejoin: "round" as const,
    "aria-hidden": true as const,
    className: cn("shrink-0", className),
  };

  switch (name) {
    case "scale":
      return (
        <svg {...common}>
          <rect x="2" y="3" width="12" height="10" rx="1.5" />
          <path d="M5 10V6h4M11 6v4H7" />
        </svg>
      );
    case "maximize":
      return (
        <svg {...common}>
          <path d="M2.5 6V3.5a1 1 0 0 1 1-1H6M10 2.5h2.5a1 1 0 0 1 1 1V6M13.5 10v2.5a1 1 0 0 1-1 1H10M6 13.5H3.5a1 1 0 0 1-1-1V10" />
        </svg>
      );
    case "minimize":
      return (
        <svg {...common}>
          <path d="M6 2.5V5a1 1 0 0 1-1 1H2.5M13.5 6H11a1 1 0 0 1-1-1V2.5M10 13.5V11a1 1 0 0 1 1-1h2.5M2.5 10H5a1 1 0 0 1 1 1v2.5" />
        </svg>
      );
    case "volumeOn":
      return (
        <svg {...common}>
          <path d="M2.5 6.25h2.5l3.25-2.75v9L5 9.75H2.5a.75.75 0 0 1-.75-.75V7a.75.75 0 0 1 .75-.75Z" />
          <path d="M10.75 5.5a3.5 3.5 0 0 1 0 5M12.75 3.75a6 6 0 0 1 0 8.5" />
        </svg>
      );
    case "volumeOff":
      return (
        <svg {...common}>
          <path d="M2.5 6.25h2.5l3.25-2.75v9L5 9.75H2.5a.75.75 0 0 1-.75-.75V7a.75.75 0 0 1 .75-.75Z" />
          <path d="M10.75 6.25l3.5 3.5M14.25 6.25l-3.5 3.5" />
        </svg>
      );
    case "camera":
      return (
        <svg {...common}>
          <path d="M2.25 5.25a1.5 1.5 0 0 1 1.5-1.5h1.5l.85-1.25h3.8l.85 1.25h1.5a1.5 1.5 0 0 1 1.5 1.5v6.5a1.5 1.5 0 0 1-1.5 1.5h-8.5a1.5 1.5 0 0 1-1.5-1.5v-6.5Z" />
          <circle cx="8" cy="8.5" r="2.25" />
        </svg>
      );
    case "power":
      return (
        <svg {...common}>
          <path d="M8 2.25v5M5.1 4.2a4.75 4.75 0 1 0 5.8 0" />
        </svg>
      );
  }
}

export function DesktopScaleControl({
  mode,
  onChange,
  className,
}: {
  mode: DesktopScaleMode;
  onChange: (next: DesktopScaleMode) => void;
  className?: string;
}) {
  const { t } = useI18n();
  const labelForMode = (m: DesktopScaleMode) => {
    if (m === "fit") return t("desktop.fit");
    if (m === "fill") return t("desktop.fill");
    return t("desktop.actual");
  };

  return (
    <DropdownMenu>
      <DropdownMenuTrigger asChild>
        <button
          type="button"
          aria-label={t("desktop.view")}
          title={`${t("desktop.view")}（${labelForMode(mode)}）`}
          className={cn(
            "inline-flex h-7 cursor-pointer items-center gap-1.5 rounded-md border border-border bg-background px-2 text-xs text-foreground transition-colors hover:bg-state-hover select-none",
            className,
          )}
        >
          <DesktopSvgIcon name="scale" size={13} className="text-muted-foreground" />
          <span>{labelForMode(mode)}</span>
          <Icon name="ChevronDown" className="size-3 text-muted-foreground" />
        </button>
      </DropdownMenuTrigger>
      <DropdownMenuContent align="center" sideOffset={6} className="w-56">
        {DESKTOP_SCALE_OPTIONS.map((opt) => (
          <DropdownMenuItem key={opt.mode} onSelect={() => onChange(opt.mode)}>
            <span className="min-w-0 flex-1">
              <span className="block font-medium">{labelForMode(opt.mode)}</span>
              <span className="block text-2xs text-muted-foreground">{opt.hint}</span>
            </span>
            {mode === opt.mode && <Icon name="Check" className="size-3.5 shrink-0" />}
          </DropdownMenuItem>
        ))}
      </DropdownMenuContent>
    </DropdownMenu>
  );
}
