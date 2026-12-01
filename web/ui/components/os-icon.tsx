import { cn } from "../lib/utils";
import { Icon } from "./icon";
import { OS_ICONS, resolveOsIconKey } from "./os-icon-paths";

export { resolveOsIconKey, deviceOsProps } from "./os-icon-paths";
export type { OsHintLike } from "./os-icon-paths";

export function OsIcon({
  os,
  osName,
  osId,
  className,
}: {
  os?: string;
  osName?: string;
  osId?: string;
  className?: string;
}) {
  const key = resolveOsIconKey(os, osName, osId);
  if (!key) {
    return (
      <Icon
        name="Monitor"
        className={cn("size-3.5 shrink-0", className)}
        style={{ color: "light-dark(#64748b, #94a3b8)" }}
        aria-hidden="true"
      />
    );
  }
  const icon = OS_ICONS[key];
  return (
    <svg
      viewBox={icon.viewBox}
      fill="currentColor"
      aria-hidden="true"
      style={{ color: icon.tint }}
      className={cn("size-3.5 shrink-0 align-middle", className)}
    >
      <path d={icon.d} />
    </svg>
  );
}
