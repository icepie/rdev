import type { DirListing } from "../../components/agent/remote-path-browser";
import { asString } from "../../components/agent/protocol";
import type { ChangedFile } from "../../components/agent/types";
import type { Rect, SplitZone } from "../../lib/split-drag";

export const MODEL_KEY = "rdev.agent.model";
export const SIDEBAR_KEY = "rdev.agent.sidebar";
export const SIDEBAR_WIDTH_KEY = "rdev.agent.sidebar.width";
export const REASONING_KEY = "rdev.agent.reasoning";
export const PANEL_OPEN_KEY = "rdev.agent.panel.open";
export const PANEL_WIDTH_KEY = "rdev.agent.panel.width";
export const PANEL_DOCK_KEY = "rdev.agent.panel.dock";
export const PANEL_FULL_KEY = "rdev.agent.panel.full";
export const SPLIT_KEY_PREFIX = "rdev.agent.split.";

/* bb panel collapse transition: 220ms cubic-bezier(0.32,0.72,0,1); the
 * duration var is 0ms until two frames after mount (no initial animation). */
export const PANEL_TRANSITION_CLASS =
  "duration-[var(--panel-collapse-duration,220ms)] ease-[cubic-bezier(0.32,0.72,0,1)] motion-reduce:transition-none";

export interface DeleteTarget {
  id: string;
  device: string;
  title: string;
  running?: boolean;
}

export interface DragState {
  id: string;
  title: string;
  x: number;
  y: number;
}

export interface DropHoverState {
  paneId: string;
  zone: SplitZone;
  rect: Rect;
}

export interface OpenFileSignal {
  path: string;
  nonce: number;
  lineStart?: number;
  lineEnd?: number;
}

export function parseDirEntries(raw: unknown): DirListing["entries"] {
  return (Array.isArray(raw) ? raw : []).flatMap((x): DirListing["entries"] => {
    if (!x || typeof x !== "object") return [];
    const o = x as { name?: unknown; path?: unknown; dir?: unknown };
    const name = asString(o.name);
    const epath = asString(o.path);
    if (!name || !epath) return [];
    return [{ name, path: epath, dir: !!o.dir }];
  });
}

export function parseChangedFiles(raw: unknown): ChangedFile[] {
  return (Array.isArray(raw) ? raw : []).flatMap((x): ChangedFile[] => {
    if (!x || typeof x !== "object") return [];
    const o = x as { path?: unknown; status?: unknown; adds?: unknown; dels?: unknown };
    const path = asString(o.path);
    if (!path) return [];
    return [
      {
        path,
        status: asString(o.status),
        adds: typeof o.adds === "number" ? o.adds : 0,
        dels: typeof o.dels === "number" ? o.dels : 0,
      },
    ];
  });
}
