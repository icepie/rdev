import {
  Activity,
  Bot,
  Check,
  Clock,
  ExternalLink,
  FolderOpen,
  Globe,
  LayoutGrid,
  Monitor,
  PanelLeft,
  Settings,
  Terminal,
  Workflow,
  type LucideIcon,
} from "lucide-react";
import {
  Suspense,
  createContext,
  useCallback,
  useEffect,
  useRef,
  useState,
  type ReactNode,
} from "react";
import { NavLink, Outlet, useLocation, useMatch, useNavigate } from "react-router-dom";
import * as DialogPrimitive from "@radix-ui/react-dialog";
import { RouteLoadingSkeleton } from "../components/loading-skeletons";
import { useServerCapabilities } from "../lib/server-capabilities";
import { DeviceRail } from "../components/device-rail";
import { themePresets, type ThemePreset } from "../lib/themes";
import { useI18n } from "../lib/i18n";
import { THEME_ACCENTS, useTheme, type ThemeChoice } from "../lib/theme";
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
  return 232;
}

function SidebarNavRow({ item, label }: { item: NavItemDef; label: string }) {
  const active = Boolean(useMatch({ path: item.to, end: item.end }));
  const ItemIcon = item.icon;
  return (
    <SidebarMenuItem>
      <SidebarMenuButton
        isActive={active}
        render={<NavLink to={item.to} end={item.end} />}
        className="h-9 rounded-[11px] px-2.5 text-[13.5px] font-medium"
      >
        <ItemIcon className="size-4 shrink-0" />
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
        <ItemIcon className="size-4" />
      </TooltipTrigger>
      <TooltipContent side="right">{label}</TooltipContent>
    </Tooltip>
  );
}

/* Pages embed their own mobile nav trigger in their header. Pages with a
 * contextual panel (device rail) inject it as a drawer section via open(). */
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
      <ItemIcon className="size-4 shrink-0" />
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
              className="flex h-9 w-full cursor-pointer items-center gap-2.5 rounded-[11px] px-2.5 text-[13.5px] font-medium text-muted-foreground transition-colors hover:bg-sidebar-hover hover:text-foreground"
            />
          )
        }
      >
        <Settings className="size-4 shrink-0" />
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

/** Compact icon rail rendered inside mobile left drawers. */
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
        <PanelLeft className="size-4" />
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
  const [mobileNavOpen, setMobileNavOpen] = useState(false);
  const [drawerSection, setDrawerSection] = useState<ReactNode>(null);
  const [sidebarOpen, setSidebarOpenState] = useState(readInitialSidebarOpen);
  const [sidebarWidth, setSidebarWidthState] = useState(readInitialSidebarWidth);
  const navTrigger = useRef<HTMLElement | null>(null);

  const setSidebarOpen = useCallback((next: boolean) => {
    setSidebarOpenState(next);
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
    setMobileNavOpen(false);
    setDrawerSection(null);
  }, [location.pathname]);

  useEffect(() => {
    const desktop = window.matchMedia("(min-width: 744px)");
    const dismiss = () => {
      if (desktop.matches) setMobileNavOpen(false);
    };
    desktop.addEventListener("change", dismiss);
    return () => desktop.removeEventListener("change", dismiss);
  }, []);

  // Cmd/Ctrl+B toggles the desktop Veynode sidebar.
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if ((e.metaKey || e.ctrlKey) && !e.shiftKey && !e.altKey && e.key.toLowerCase() === "b") {
        const target = e.target as HTMLElement | null;
        if (target && ["INPUT", "TEXTAREA", "SELECT"].includes(target.tagName)) return;
        e.preventDefault();
        setSidebarOpen(!sidebarOpen);
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [sidebarOpen, setSidebarOpen]);

  return (
    <SidebarProvider
      ref={shellRef}
      open={sidebarOpen}
      onOpenChange={setSidebarOpen}
      className="relative h-full min-h-0 overflow-hidden max-md:pt-[env(safe-area-inset-top)] max-md:pr-[env(safe-area-inset-right)] max-md:pb-[var(--app-safe-area-bottom,env(safe-area-inset-bottom))] max-md:pl-[env(safe-area-inset-left)]"
    >
      {/* Desktop / Tablet (>= 744px): Veynode dotted-paper inset sidebar */}
      <Sidebar variant="inset">
        <SidebarHeader className="flex-row items-center justify-between px-2.5 pt-2 pb-1">
          <NavLink
            to="/"
            className="flex items-center gap-2 rounded-[10px] px-1.5 py-1 text-sm font-semibold tracking-tight text-foreground transition-colors hover:bg-sidebar-hover"
          >
            <span className="flex size-6 items-center justify-center rounded-[7px] bg-primary text-primary-foreground shadow-xs">
              <Terminal className="size-3.5" />
            </span>
            <span>RDev</span>
          </NavLink>
          <Tooltip>
            <TooltipTrigger
              render={
                <Button
                  variant="ghost"
                  size="icon-sm"
                  aria-label={t("rail.collapse")}
                  onClick={() => setSidebarOpen(false)}
                  className="text-muted-foreground hover:bg-sidebar-hover hover:text-foreground"
                />
              }
            >
              <PanelLeft className="size-4" />
            </TooltipTrigger>
            <TooltipContent side="right">{t("rail.collapse")}</TooltipContent>
          </Tooltip>
        </SidebarHeader>

        <SidebarContent className="px-1.5 py-1">
          <SidebarGroup className="p-1">
            <SidebarGroupLabel className="px-2.5 text-[11px] tracking-wider uppercase">
              {t("nav.workspace")}
            </SidebarGroupLabel>
            <SidebarMenu className="gap-0.5">
              {workspaceItems.map((item) => (
                <SidebarNavRow key={item.to} item={item} label={t(item.key)} />
              ))}
            </SidebarMenu>
          </SidebarGroup>

          <SidebarGroup className="p-1">
            <SidebarGroupLabel className="px-2.5 text-[11px] tracking-wider uppercase">
              {t("nav.tools")}
            </SidebarGroupLabel>
            <SidebarMenu className="gap-0.5">
              {toolItems.map((item) => (
                <SidebarNavRow key={item.to} item={item} label={t(item.key)} />
              ))}
            </SidebarMenu>
          </SidebarGroup>
        </SidebarContent>

        <SidebarFooter className="p-2">
          <SettingsMenu />
        </SidebarFooter>

        <SidebarResizer
          width={sidebarWidth}
          onWidthChange={setSidebarWidth}
        />
      </Sidebar>

      {/* Mobile (< 744px): left slide-over drawer with Veynode paper surface */}
      <DialogPrimitive.Root open={mobileNavOpen} onOpenChange={setMobileNavOpen}>
        <DialogPrimitive.Portal>
          <DialogPrimitive.Overlay className="fixed inset-0 z-40 bg-black/35 backdrop-blur-[2px] data-[state=open]:animate-in data-[state=closed]:animate-out fade-in-0 fade-out-0 duration-200 motion-reduce:animate-none md:hidden" />
          <DialogPrimitive.Content
            aria-describedby={undefined}
            onCloseAutoFocus={(event) => {
              event.preventDefault();
              if (navTrigger.current?.isConnected) navTrigger.current.focus();
            }}
            className="fixed inset-y-0 left-0 z-50 flex w-[min(calc(100vw-48px),360px)] overflow-hidden border-r border-border bg-[var(--paper-color)] pt-[env(safe-area-inset-top)] pb-[env(safe-area-inset-bottom)] pl-12 shadow-xl outline-none data-[state=open]:animate-in data-[state=open]:slide-in-from-left data-[state=closed]:animate-out data-[state=closed]:slide-out-to-left duration-[220ms] ease-[cubic-bezier(0.32,0.72,0,1)] motion-reduce:animate-none md:hidden"
          >
            <DialogPrimitive.Title className="sr-only">{t("nav.label")}</DialogPrimitive.Title>
            <MobileWorkspaceNavigation onClose={() => setMobileNavOpen(false)} />
            <div className="flex min-h-0 min-w-0 flex-1 flex-col overflow-y-auto bg-background">
              {drawerSection ?? (
                <DeviceRail
                  onPick={(device) => {
                    setMobileNavOpen(false);
                    navigate(`/agent?device=${encodeURIComponent(device)}`);
                  }}
                />
              )}
            </div>
          </DialogPrimitive.Content>
        </DialogPrimitive.Portal>
      </DialogPrimitive.Root>

      {/* Main Sheet: Veynode elevated white/dark sheet over the dotted paper */}
      <SidebarInset className="min-h-0 min-w-0 overflow-auto">
        {!sidebarOpen && (
          <div className="pointer-events-none fixed top-3 left-3 z-30 hidden md:block">
            <Tooltip>
              <TooltipTrigger
                render={
                  <Button
                    variant="outline"
                    size="icon-sm"
                    aria-label={t("rail.expand")}
                    onClick={() => setSidebarOpen(true)}
                    className="pointer-events-auto rounded-full bg-raised/90 shadow-sm backdrop-blur-md"
                  />
                }
              >
                <PanelLeft className="size-4" />
              </TooltipTrigger>
              <TooltipContent side="right">{t("rail.expand")}</TooltipContent>
            </Tooltip>
          </div>
        )}

        <MobileNavContext.Provider
          value={{
            open: (section) => {
              navTrigger.current =
                document.activeElement instanceof HTMLElement
                  ? document.activeElement
                  : null;
              setDrawerSection(section ?? null);
              setMobileNavOpen(true);
            },
            close: () => setMobileNavOpen(false),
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
  );
}
