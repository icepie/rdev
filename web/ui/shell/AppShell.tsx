import {
  Activity,
  Bot,
  Check,
  Clock,
  ExternalLink,
  FolderOpen,
  Globe,
  LayoutGrid,
  Lock,
  Monitor,
  PanelLeft,
  RefreshCw,
  Search,
  Settings,
  Terminal,
  Workflow,
  X,
  type LucideIcon,
} from "lucide-react";
import {
  Suspense,
  createContext,
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
  type ReactNode,
} from "react";
import { NavLink, Outlet, useLocation, useMatch, useNavigate } from "react-router-dom";
import * as DialogPrimitive from "@radix-ui/react-dialog";
import { RouteLoadingSkeleton } from "../components/loading-skeletons";
import { useServerCapabilities } from "../lib/server-capabilities";
import { DEVICE_DRAG_MIME } from "../components/device-rail";
import { CountryFlag } from "../components/country-flag";
import { OsIcon } from "../components/os-icon";
import { deviceOsProps } from "../components/os-icon-paths";
import { themePresets, type ThemePreset } from "../lib/themes";
import { useI18n } from "../lib/i18n";
import { useDevices } from "../lib/devices";
import { matchesRegionQuery } from "../lib/regions";
import { THEME_ACCENTS, useTheme, type ThemeChoice } from "../lib/theme";
import {
  ShellSidebarContext,
  type ShellDevicePicker,
} from "../lib/shell-sidebar";
import { cn } from "../lib/utils";
import { useMobileViewport } from "../hooks/use-mobile-viewport";
import { useIsCompactViewport } from "../components/hooks/use-compact-viewport";
import { useRailControl } from "../lib/rail-control";
import {
  Button,
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuGroup,
  DropdownMenuItem,
  DropdownMenuLabel,
  DropdownMenuSeparator,
  DropdownMenuTrigger,
  Input,
  Sidebar,
  SidebarContent,
  SidebarFooter,
  SidebarGroup,
  SidebarGroupLabel,
  SidebarHeader,
  SidebarInset,
  SidebarMenu,
  SidebarMenuButton,
  SidebarMenuItem,
  SidebarProvider,
  SidebarResizer,
  Tooltip,
  TooltipContent,
  TooltipTrigger,
} from "../veynode";

interface NavItemDef {
  to: string;
  key: string;
  icon: LucideIcon;
  group: "workspace" | "tools";
  end?: boolean;
}

const NAV_ITEMS: readonly NavItemDef[] = [
  { to: "/", key: "nav.dashboard", icon: LayoutGrid, group: "workspace", end: true },
  { to: "/terminal", key: "nav.terminal", icon: Terminal, group: "workspace" },
  { to: "/remote-desktop", key: "nav.desktop", icon: Monitor, group: "workspace" },
  { to: "/files", key: "nav.files", icon: FolderOpen, group: "workspace" },
  { to: "/agent", key: "nav.agent", icon: Bot, group: "workspace" },
  { to: "/monitor", key: "nav.monitor", icon: Activity, group: "tools" },
  { to: "/batch", key: "nav.batch", icon: Workflow, group: "tools" },
  { to: "/tasks", key: "nav.tasks", icon: Clock, group: "tools" },
  { to: "/browser", key: "nav.browser", icon: Globe, group: "tools" },
];

function useNavigationItems() {
  const { browserEnabled } = useServerCapabilities();
  return NAV_ITEMS.filter((item) => item.to !== "/browser" || browserEnabled);
}

const THEME_CHOICES: { value: ThemeChoice; key: string }[] = [
  { value: "auto", key: "theme.auto" },
  { value: "light", key: "theme.light" },
  { value: "dark", key: "theme.dark" },
];

const SIDEBAR_OPEN_KEY = "rdevSidebarOpen";
const SIDEBAR_WIDTH_KEY = "rdevSidebarWidth";
// Below 1024px (tablets & phones), the sidebar overlays the sheet as a slide-over
// drawer instead of consuming horizontal workspace width beside the sheet.
const DOCKED_BREAKPOINT_QUERY = "(min-width: 1024px)";

function readInitialSidebarOpen(): boolean {
  try {
    const raw = localStorage.getItem(SIDEBAR_OPEN_KEY);
    if (raw === "0") return false;
    if (raw === "1") return true;
  } catch {
    /* ignore */
  }
  return true;
}

function readInitialSidebarWidth(): number {
  try {
    const raw = Number(localStorage.getItem(SIDEBAR_WIDTH_KEY));
    if (Number.isFinite(raw) && raw >= 220 && raw <= 360) return raw;
  } catch {
    /* ignore */
  }
  return 248;
}

function SidebarNavRow({
  item,
  label,
  onNavigate,
}: {
  item: NavItemDef;
  label: string;
  onNavigate?: () => void;
}) {
  const active = Boolean(useMatch({ path: item.to, end: item.end }));
  const ItemIcon = item.icon;
  return (
    <SidebarMenuItem>
      <SidebarMenuButton
        isActive={active}
        render={<NavLink to={item.to} end={item.end} onClick={onNavigate} />}
        className="h-8.5 rounded-[10px] px-2.5 text-[13.5px] font-medium pointer-coarse:h-10"
      >
        <ItemIcon className="size-4 shrink-0" strokeWidth={1.75} />
        <span className="truncate">{label}</span>
      </SidebarMenuButton>
    </SidebarMenuItem>
  );
}

const RAIL_BUTTON_CLASS =
  "flex size-8 shrink-0 pointer-coarse:size-9 items-center justify-center rounded-[10px] text-muted-foreground transition-colors hover:bg-sidebar-hover hover:text-foreground";

function MobileRailLink({ item, label }: { item: NavItemDef; label: string }) {
  const active = Boolean(useMatch({ path: item.to, end: item.end }));
  const ItemIcon = item.icon;
  return (
    <Tooltip>
      <TooltipTrigger
        render={
          <NavLink
            to={item.to}
            end={item.end}
            aria-label={label}
            className={cn(
              RAIL_BUTTON_CLASS,
              active && "bg-sidebar-active text-foreground",
            )}
          />
        }
      >
        <ItemIcon className="size-4" strokeWidth={1.75} />
      </TooltipTrigger>
      <TooltipContent side="right">{label}</TooltipContent>
    </Tooltip>
  );
}

export interface MobileNavCtx {
  open: (section?: ReactNode) => void;
  close: () => void;
}
export const MobileNavContext = createContext<MobileNavCtx>({
  open: () => {},
  close: () => {},
});

export function MobileNavList() {
  const navItems = useNavigationItems();
  const { t } = useI18n();
  return (
    <>
      {navItems.map((item) => (
        <MobileNavLink key={item.to} item={item} label={t(item.key)} />
      ))}
    </>
  );
}

function MobileNavLink({ item, label }: { item: NavItemDef; label: string }) {
  const active = Boolean(useMatch({ path: item.to, end: item.end }));
  const ItemIcon = item.icon;
  return (
    <NavLink
      to={item.to}
      end={item.end}
      className={cn(
        "flex h-10 items-center gap-2.5 rounded-[12px] px-3 text-sm font-medium transition-colors",
        active
          ? "bg-sidebar-active text-foreground"
          : "text-muted-foreground hover:bg-sidebar-hover hover:text-foreground",
      )}
    >
      <ItemIcon className="size-4 shrink-0" strokeWidth={1.75} />
      {label}
    </NavLink>
  );
}

function SettingsMenu({ compact = false }: { compact?: boolean }) {
  const { t, lang, setLang } = useI18n();
  const { choice, setChoice, preset, setPreset, accent, setAccent } = useTheme();

  return (
    <DropdownMenu>
      <DropdownMenuTrigger
        render={
          compact ? (
            <button
              type="button"
              aria-label={t("nav.settings")}
              className={cn(RAIL_BUTTON_CLASS, "mt-auto cursor-pointer")}
            />
          ) : (
            <button
              type="button"
              aria-label={t("nav.settings")}
              className="flex h-9 w-full cursor-pointer items-center gap-2.5 rounded-[10px] px-2.5 text-[13.5px] font-medium text-muted-foreground transition-colors hover:bg-sidebar-hover hover:text-foreground"
            />
          )
        }
      >
        <Settings className="size-4 shrink-0" strokeWidth={1.75} />
        {!compact && <span className="flex-1 truncate text-left">{t("nav.settings")}</span>}
      </DropdownMenuTrigger>
      <DropdownMenuContent side="right" align="end" className="w-60">
        <DropdownMenuGroup>
          <DropdownMenuLabel>{t("theme.toggle")}</DropdownMenuLabel>
          {THEME_CHOICES.map((theme) => (
            <DropdownMenuItem key={theme.value} onClick={() => setChoice(theme.value)}>
              <span className="flex-1">{t(theme.key)}</span>
              {choice === theme.value && <Check className="size-4 text-primary" />}
            </DropdownMenuItem>
          ))}
        </DropdownMenuGroup>
        <DropdownMenuSeparator />
        <DropdownMenuGroup>
          <DropdownMenuLabel>{t("theme.accent")}</DropdownMenuLabel>
          <div className="flex items-center gap-1.5 px-2 py-1.5">
            {THEME_ACCENTS.map((item) => (
              <button
                key={item.id}
                type="button"
                title={item.label}
                aria-label={item.label}
                aria-pressed={accent === item.id}
                onClick={() => setAccent(item.id)}
                className={cn(
                  "flex size-6 cursor-pointer items-center justify-center rounded-full transition-transform hover:scale-110",
                  accent === item.id && "ring-2 ring-foreground/40 ring-offset-2 ring-offset-popover",
                )}
                style={{ backgroundColor: item.swatch }}
              >
                {accent === item.id && <Check className="size-3.5 text-white" />}
              </button>
            ))}
          </div>
        </DropdownMenuGroup>
        <DropdownMenuSeparator />
        <DropdownMenuGroup>
          <DropdownMenuLabel>{t("theme.palette")}</DropdownMenuLabel>
          {(Object.keys(themePresets) as ThemePreset[]).map((id) => (
            <DropdownMenuItem key={id} onClick={() => setPreset(id)}>
              <span className="flex-1">{themePresets[id].label}</span>
              {preset === id && <Check className="size-4 text-primary" />}
            </DropdownMenuItem>
          ))}
        </DropdownMenuGroup>
        <DropdownMenuSeparator />
        <DropdownMenuGroup>
          <DropdownMenuLabel>{t("lang.label")}</DropdownMenuLabel>
          {(["zh", "en"] as const).map((language) => (
            <DropdownMenuItem key={language} onClick={() => setLang(language)}>
              <span className="flex-1">{language === "zh" ? "中文" : "English"}</span>
              {lang === language && <Check className="size-4 text-primary" />}
            </DropdownMenuItem>
          ))}
        </DropdownMenuGroup>
        <DropdownMenuSeparator />
        <DropdownMenuItem
          render={<a href="https://github.com/icepie/rdev" target="_blank" rel="noreferrer" />}
        >
          <span className="flex-1">GitHub</span>
          <ExternalLink className="size-3.5 text-muted-foreground" />
        </DropdownMenuItem>
      </DropdownMenuContent>
    </DropdownMenu>
  );
}

/** Unified online devices list rendered inside the single Veynode sidebar. */
function SidebarDevicesSection({
  selectedDevice,
  onPickDevice,
}: {
  selectedDevice?: string;
  onPickDevice: (deviceId: string) => void;
}) {
  const { devices, loading, error, refresh } = useDevices();
  const { t } = useI18n();
  const [searchOpen, setSearchOpen] = useState(false);
  const [query, setQuery] = useState("");
  const search = query.trim().toLocaleLowerCase();

  const visibleDevices = useMemo(
    () =>
      devices.filter(
        (d) =>
          d.id.toLocaleLowerCase().includes(search) ||
          d.displayName?.toLocaleLowerCase().includes(search) ||
          matchesRegionQuery(d.region, search),
      ),
    [devices, search],
  );
  const MAX_SIDEBAR_DEVICES = 60;
  const displayedDevices = useMemo(() => {
    if (visibleDevices.length <= MAX_SIDEBAR_DEVICES) return visibleDevices;
    const head = visibleDevices.slice(0, MAX_SIDEBAR_DEVICES);
    if (selectedDevice && !head.some((d) => d.id === selectedDevice)) {
      const selected = visibleDevices.find((d) => d.id === selectedDevice);
      if (selected) return [selected, ...head.slice(0, MAX_SIDEBAR_DEVICES - 1)];
    }
    return head;
  }, [visibleDevices, selectedDevice]);
  const hiddenDeviceCount = visibleDevices.length - displayedDevices.length;

  return (
    <SidebarGroup className="p-1 pt-2">
      <div className="flex items-center gap-1 px-2 pb-1">
        <SidebarGroupLabel className="h-auto flex-1 px-0.5 text-[11px] tracking-wider uppercase">
          {t("rail.devices")}
        </SidebarGroupLabel>
        <span className="rounded-full bg-sidebar-hover px-1.5 py-0.5 font-mono text-[10px] font-medium tabular-nums text-muted-foreground">
          {devices.length}
        </span>
        <button
          type="button"
          aria-label={t("rail.search")}
          aria-expanded={searchOpen}
          onClick={() => {
            setSearchOpen((prev) => !prev);
            setQuery("");
          }}
          className="flex size-6 cursor-pointer items-center justify-center rounded-[7px] text-muted-foreground transition-colors hover:bg-sidebar-hover hover:text-foreground"
        >
          <Search className="size-3.5" strokeWidth={1.75} />
        </button>
        <button
          type="button"
          aria-label={t("files.refresh")}
          onClick={() => refresh()}
          className="flex size-6 cursor-pointer items-center justify-center rounded-[7px] text-muted-foreground transition-colors hover:bg-sidebar-hover hover:text-foreground"
        >
          <RefreshCw className={cn("size-3.5", loading && "animate-spin")} strokeWidth={1.75} />
        </button>
      </div>

      {searchOpen && (
        <div className="px-1.5 pb-1.5">
          <Input
            autoFocus
            value={query}
            onChange={(e) => setQuery(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === "Escape") {
                setQuery("");
                setSearchOpen(false);
              }
            }}
            placeholder={t("rail.search")}
            aria-label={t("rail.search")}
            className="h-8 rounded-[9px] text-xs"
          />
        </div>
      )}

      {error && (
        <div className="px-2.5 py-1 text-xs text-[var(--failed)]">{error}</div>
      )}

      <SidebarMenu className="gap-0.5">
        {displayedDevices.map((d) => {
          const active = d.id === selectedDevice;
          const label =
            d.displayName && d.displayName !== d.id
              ? `${d.displayName} (${d.id})`
              : d.id;
          return (
            <SidebarMenuItem key={d.id}>
              <button
                type="button"
                draggable
                data-slot="sidebar-menu-button"
                data-active={active ? "" : undefined}
                aria-pressed={active}
                title={label}
                onDragStart={(e) => {
                  e.dataTransfer.setData(DEVICE_DRAG_MIME, d.id);
                  e.dataTransfer.effectAllowed = "copy";
                }}
                onClick={() => onPickDevice(d.id)}
                className={cn(
                  "flex h-8.5 w-full cursor-pointer items-center gap-2 rounded-[10px] px-2.5 text-left text-[13px] transition-colors pointer-coarse:h-10",
                  active
                    ? "bg-sidebar-active font-medium text-foreground"
                    : "text-sidebar-foreground/90 hover:bg-sidebar-hover hover:text-foreground",
                )}
              >
                <OsIcon
                  {...deviceOsProps(d)}
                  className="size-3.5 shrink-0 text-muted-foreground"
                />
                {d.region?.countryCode && (
                  <CountryFlag code={d.region.countryCode} className="h-[11px] w-[15px] shrink-0" />
                )}
                <span className="min-w-0 flex-1 truncate">{label}</span>
                <span
                  className="size-1.5 shrink-0 rounded-full bg-[var(--done)]"
                  aria-hidden="true"
                />
                {d.hasPassword && (
                  <Lock className="size-3 shrink-0 text-muted-foreground/80" strokeWidth={1.75} />
                )}
              </button>
            </SidebarMenuItem>
          );
        })}
        {hiddenDeviceCount > 0 && (
          <div className="px-2.5 py-1.5 text-[11px] text-muted-foreground">
            +{hiddenDeviceCount} · {t("rail.search")}
          </div>
        )}
        {!loading && visibleDevices.length === 0 && (
          <div className="px-2.5 py-2 text-xs text-muted-foreground">
            {t("rail.empty")}
          </div>
        )}
      </SidebarMenu>
    </SidebarGroup>
  );
}

/** Shared body rendered in both the desktop docked sidebar and the tablet/mobile drawer. */
function UnifiedSidebarBody({
  workspaceItems,
  toolItems,
  selectedDevice,
  onPickDevice,
  onClose,
  onNavigate,
  isOverlay,
}: {
  workspaceItems: readonly NavItemDef[];
  toolItems: readonly NavItemDef[];
  selectedDevice?: string;
  onPickDevice: (deviceId: string) => void;
  onClose: () => void;
  onNavigate?: () => void;
  isOverlay: boolean;
}) {
  const { t } = useI18n();
  return (
    <>
      <SidebarHeader className="flex-row items-center justify-between px-2.5 pt-2 pb-1">
        <NavLink
          to="/"
          onClick={onNavigate}
          className="flex items-center gap-2 rounded-[10px] px-1.5 py-1 text-sm font-semibold tracking-tight text-foreground transition-colors hover:bg-sidebar-hover"
        >
          <span className="flex size-6 items-center justify-center rounded-[7px] bg-primary text-primary-foreground shadow-xs">
            <Terminal className="size-3.5" strokeWidth={2} />
          </span>
          <span>RDev</span>
        </NavLink>
        <Button
          variant="ghost"
          size="icon-sm"
          aria-label={t("rail.collapse")}
          onClick={onClose}
          className="text-muted-foreground hover:bg-sidebar-hover hover:text-foreground"
        >
          {isOverlay ? (
            <X className="size-4" strokeWidth={1.75} />
          ) : (
            <PanelLeft className="size-4" strokeWidth={1.75} />
          )}
        </Button>
      </SidebarHeader>

      <SidebarContent className="px-1.5 py-1">
        <SidebarGroup className="p-1">
          <SidebarGroupLabel className="px-2.5 text-[11px] tracking-wider uppercase">
            {t("nav.workspace")}
          </SidebarGroupLabel>
          <SidebarMenu className="gap-0.5">
            {workspaceItems.map((item) => (
              <SidebarNavRow
                key={item.to}
                item={item}
                label={t(item.key)}
                onNavigate={onNavigate}
              />
            ))}
          </SidebarMenu>
        </SidebarGroup>

        <SidebarGroup className="p-1">
          <SidebarGroupLabel className="px-2.5 text-[11px] tracking-wider uppercase">
            {t("nav.tools")}
          </SidebarGroupLabel>
          <SidebarMenu className="gap-0.5">
            {toolItems.map((item) => (
              <SidebarNavRow
                key={item.to}
                item={item}
                label={t(item.key)}
                onNavigate={onNavigate}
              />
            ))}
          </SidebarMenu>
        </SidebarGroup>

        <SidebarDevicesSection
          selectedDevice={selectedDevice}
          onPickDevice={onPickDevice}
        />
      </SidebarContent>

      <SidebarFooter className="p-2">
        <SettingsMenu />
      </SidebarFooter>
    </>
  );
}

/** Legacy compact icon rail kept for Agent mobile drawer compatibility. */
export function MobileWorkspaceNavigation({ onClose }: { onClose?: () => void } = {}) {
  const navItems = useNavigationItems();
  const { t } = useI18n();
  const railControl = useRailControl();
  return (
    <nav
      aria-label={t("nav.label")}
      className="absolute inset-y-0 left-0 flex w-12 flex-col items-center gap-0.5 overflow-y-auto border-r border-border bg-[var(--paper-color)] pt-[max(0.5rem,env(safe-area-inset-top))] pb-[max(0.5rem,env(safe-area-inset-bottom))] md:hidden"
    >
      <button
        type="button"
        aria-label={t("rail.collapse")}
        onClick={onClose ?? railControl?.toggle}
        className={cn(RAIL_BUTTON_CLASS, "mb-2 shrink-0 cursor-pointer")}
      >
        <PanelLeft className="size-4" strokeWidth={1.75} />
      </button>
      {navItems.map((item) => (
        <MobileRailLink key={item.to} item={item} label={t(item.key)} />
      ))}
      <SettingsMenu compact />
    </nav>
  );
}

export function AppShell() {
  const navItems = useNavigationItems();
  const workspaceItems = navItems.filter((item) => item.group === "workspace");
  const toolItems = navItems.filter((item) => item.group === "tools");
  const navigate = useNavigate();
  const shellRef = useRef<HTMLDivElement>(null);
  const compactViewport = useIsCompactViewport();
  useMobileViewport(shellRef, compactViewport);
  const { t } = useI18n();
  const location = useLocation();

  const [isDockedViewport, setIsDockedViewport] = useState(() =>
    typeof window !== "undefined"
      ? window.matchMedia(DOCKED_BREAKPOINT_QUERY).matches
      : true,
  );
  const [desktopSidebarOpen, setDesktopSidebarOpenState] = useState(readInitialSidebarOpen);
  const [overlayOpen, setOverlayOpen] = useState(false);
  const [sidebarWidth, setSidebarWidthState] = useState(readInitialSidebarWidth);
  const [devicePicker, setDevicePicker] = useState<ShellDevicePicker | null>(null);
  const navTrigger = useRef<HTMLElement | null>(null);

  const overlayMode = !isDockedViewport;

  useEffect(() => {
    const mq = window.matchMedia(DOCKED_BREAKPOINT_QUERY);
    const sync = () => {
      setIsDockedViewport(mq.matches);
      if (mq.matches) setOverlayOpen(false);
    };
    sync();
    mq.addEventListener("change", sync);
    return () => mq.removeEventListener("change", sync);
  }, []);

  const setDesktopSidebarOpen = useCallback((next: boolean) => {
    setDesktopSidebarOpenState(next);
    try {
      localStorage.setItem(SIDEBAR_OPEN_KEY, next ? "1" : "0");
    } catch {
      /* ignore */
    }
  }, []);

  const setSidebarWidth = useCallback((width: number) => {
    setSidebarWidthState(width);
    try {
      localStorage.setItem(SIDEBAR_WIDTH_KEY, String(width));
    } catch {
      /* ignore */
    }
  }, []);

  useEffect(() => {
    setOverlayOpen(false);
  }, [location.pathname]);

  const openSidebar = useCallback(() => {
    if (overlayMode) {
      navTrigger.current =
        document.activeElement instanceof HTMLElement ? document.activeElement : null;
      setOverlayOpen(true);
    } else {
      setDesktopSidebarOpen(true);
    }
  }, [overlayMode, setDesktopSidebarOpen]);

  const toggleSidebar = useCallback(() => {
    if (overlayMode) {
      setOverlayOpen((prev) => !prev);
    } else {
      setDesktopSidebarOpen(!desktopSidebarOpen);
    }
  }, [overlayMode, desktopSidebarOpen, setDesktopSidebarOpen]);

  // Cmd/Ctrl+B toggles the unified sidebar.
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if ((e.metaKey || e.ctrlKey) && !e.shiftKey && !e.altKey && e.key.toLowerCase() === "b") {
        const target = e.target as HTMLElement | null;
        if (target && ["INPUT", "TEXTAREA", "SELECT"].includes(target.tagName)) return;
        e.preventDefault();
        toggleSidebar();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [toggleSidebar]);

  const handlePickDevice = useCallback(
    (deviceId: string) => {
      if (devicePicker) {
        devicePicker.onDevicePick(deviceId);
      } else if (location.pathname.startsWith("/agent")) {
        navigate(`/agent?device=${encodeURIComponent(deviceId)}`);
      } else {
        navigate(`/terminal?device=${encodeURIComponent(deviceId)}`);
      }
      if (overlayMode) {
        setOverlayOpen(false);
      }
    },
    [devicePicker, location.pathname, navigate, overlayMode],
  );

  const registerDevicePicker = useCallback((picker: ShellDevicePicker | null) => {
    setDevicePicker(picker);
  }, []);

  const shellCtx = useMemo(
    () => ({
      isUnified: true,
      sidebarOpen: overlayMode ? overlayOpen : desktopSidebarOpen,
      overlayMode,
      openSidebar,
      toggleSidebar,
      registerDevicePicker,
    }),
    [overlayMode, overlayOpen, desktopSidebarOpen, openSidebar, toggleSidebar, registerDevicePicker],
  );

  return (
    <ShellSidebarContext.Provider value={shellCtx}>
      <SidebarProvider
        ref={shellRef}
        open={isDockedViewport && desktopSidebarOpen}
        onOpenChange={(next) => {
          if (isDockedViewport) setDesktopSidebarOpen(next);
        }}
        className="relative h-full min-h-0 overflow-hidden max-md:pt-[env(safe-area-inset-top)] max-md:pr-[env(safe-area-inset-right)] max-md:pb-[var(--app-safe-area-bottom,env(safe-area-inset-bottom))] max-md:pl-[env(safe-area-inset-left)]"
      >
        {/* Desktop (>= 1024px): Single unified docked sidebar on dotted paper */}
        {isDockedViewport && (
          <Sidebar variant="inset">
            <UnifiedSidebarBody
              workspaceItems={workspaceItems}
              toolItems={toolItems}
              selectedDevice={devicePicker?.selectedDevice}
              onPickDevice={handlePickDevice}
              onClose={() => setDesktopSidebarOpen(false)}
              isOverlay={false}
            />
            <SidebarResizer
              width={sidebarWidth}
              onWidthChange={setSidebarWidth}
            />
          </Sidebar>
        )}

        {/* Tablet & Mobile (< 1024px): Slide-over overlay drawer on dotted paper */}
        <DialogPrimitive.Root open={overlayMode && overlayOpen} onOpenChange={setOverlayOpen}>
          <DialogPrimitive.Portal>
            <DialogPrimitive.Overlay className="fixed inset-0 z-40 bg-black/35 backdrop-blur-[2px] data-[state=open]:animate-in data-[state=closed]:animate-out fade-in-0 fade-out-0 duration-200 motion-reduce:animate-none" />
            <DialogPrimitive.Content
              aria-describedby={undefined}
              onCloseAutoFocus={(event) => {
                event.preventDefault();
                if (navTrigger.current?.isConnected) navTrigger.current.focus();
              }}
              className="fixed inset-y-0 left-0 z-50 flex w-[min(300px,86vw)] flex-col overflow-hidden border-r border-border bg-[var(--paper-color)] pt-[env(safe-area-inset-top)] pb-[env(safe-area-inset-bottom)] shadow-[var(--shadow-dialog)] outline-none data-[state=open]:animate-in data-[state=open]:slide-in-from-left data-[state=closed]:animate-out data-[state=closed]:slide-out-to-left duration-[220ms] ease-[cubic-bezier(0.32,0.72,0,1)] motion-reduce:animate-none"
            >
              <DialogPrimitive.Title className="sr-only">{t("nav.label")}</DialogPrimitive.Title>
              <UnifiedSidebarBody
                workspaceItems={workspaceItems}
                toolItems={toolItems}
                selectedDevice={devicePicker?.selectedDevice}
                onPickDevice={handlePickDevice}
                onClose={() => setOverlayOpen(false)}
                onNavigate={() => setOverlayOpen(false)}
                isOverlay
              />
            </DialogPrimitive.Content>
          </DialogPrimitive.Portal>
        </DialogPrimitive.Root>

        {/* Main Sheet: Veynode elevated white/dark sheet over the dotted paper */}
        <SidebarInset className="min-h-0 min-w-0 overflow-auto lg:peer-data-[variant=inset]:m-2 lg:peer-data-[variant=inset]:ml-0">
          <MobileNavContext.Provider
            value={{
              open: () => openSidebar(),
              close: () => setOverlayOpen(false),
            }}
          >
            <Suspense
              fallback={
                <RouteLoadingSkeleton
                  label={t("common.loading")}
                  chat={location.pathname.startsWith("/agent")}
                />
              }
            >
              <Outlet />
            </Suspense>
          </MobileNavContext.Provider>
        </SidebarInset>
      </SidebarProvider>
    </ShellSidebarContext.Provider>
  );
}
