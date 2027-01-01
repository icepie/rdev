import {
  AlertCircle as LucideAlertCircle,
  AlertTriangle as LucideAlertTriangle,
  Archive as LucideArchive,
  Ban as LucideBan,
  BarChart3 as LucideBarChart3,
  Bot as LucideBot,
  Bug as LucideBug,
  Check as LucideCheck,
  CheckCircle2 as LucideCheckCircle2,
  ChevronDown as LucideChevronDown,
  ChevronLeft as LucideChevronLeft,
  ChevronRight as LucideChevronRight,
  ChevronsDown as LucideChevronsDown,
  ChevronsUp as LucideChevronsUp,
  ChevronUp as LucideChevronUp,
  Circle as LucideCircle,
  Clock as LucideClock,
  Code2 as LucideCode2,
  Copy as LucideCopy,
  Download as LucideDownload,
  Eye as LucideEye,
  Files as LucideFiles,
  Filter as LucideFilter,
  Folder as LucideFolder,
  FolderGit2 as LucideFolderGit2,
  FolderPlus as LucideFolderPlus,
  FolderSync as LucideFolderSync,
  GitBranch as LucideGitBranch,
  Globe as LucideGlobe,
  HelpCircle as LucideHelpCircle,
  Home as LucideHome,
  Inbox as LucideInbox,
  Info as LucideInfo,
  KeyRound as LucideKeyRound,
  Keyboard as LucideKeyboard,
  LayoutGrid as LucideLayoutGrid,
  List as LucideList,
  ListTodo as LucideListTodo,
  Loader2 as LucideLoader2,
  Lock as LucideLock,
  LockOpen as LucideLockOpen,
  Maximize2 as LucideMaximize2,
  MessageSquare as LucideMessageSquare,
  MessageSquarePlus as LucideMessageSquarePlus,
  Minimize2 as LucideMinimize2,
  Monitor as LucideMonitor,
  Moon as LucideMoon,
  MoreHorizontal as LucideMoreHorizontal,
  Package as LucidePackage,
  PanelBottom as LucidePanelBottom,
  PanelLeft as LucidePanelLeft,
  PanelRight as LucidePanelRight,
  PanelTop as LucidePanelTop,
  Pencil as LucidePencil,
  Pin as LucidePin,
  Plus as LucidePlus,
  Radio as LucideRadio,
  RefreshCw as LucideRefreshCw,
  Rocket as LucideRocket,
  RotateCcw as LucideRotateCcw,
  Search as LucideSearch,
  Send as LucideSend,
  Settings as LucideSettings,
  SlidersHorizontal as LucideSlidersHorizontal,
  Square as LucideSquare,
  Sun as LucideSun,
  Target as LucideTarget,
  Terminal as LucideTerminal,
  Trash2 as LucideTrash2,
  Upload as LucideUpload,
  UserPlus as LucideUserPlus,
  Workflow as LucideWorkflow,
  WrapText as LucideWrapText,
  X as LucideX,
  XCircle as LucideXCircle,
  Zap as LucideZap,
  type LucideIcon,
} from "lucide-react";
import PinIcon from "@hugeicons/core-free-icons/PinIcon";
import GithubIcon from "@hugeicons/core-free-icons/GithubIcon";
import LockIcon from "@hugeicons/core-free-icons/LockIcon";
import Menu02Icon from "@hugeicons/core-free-icons/Menu02Icon";
import TimeScheduleIcon from "@hugeicons/core-free-icons/TimeScheduleIcon";
import {
  Component,
  createContext,
  useContext,
  type CSSProperties,
  type ReactNode,
} from "react";
import { HugeiconsIcon, type IconSvgElement } from "@hugeicons/react";
import Alert02Icon from "@hugeicons/core-free-icons/Alert02Icon";
import AlertCircleIcon from "@hugeicons/core-free-icons/AlertCircleIcon";
import AppWindowIcon from "@hugeicons/core-free-icons/AppWindowIcon";
import Archive03Icon from "@hugeicons/core-free-icons/Archive03Icon";
import ArrowDown01Icon from "@hugeicons/core-free-icons/ArrowDown01Icon";
import ArrowDown02Icon from "@hugeicons/core-free-icons/ArrowDown02Icon";
import ArrowUp02Icon from "@hugeicons/core-free-icons/ArrowUp02Icon";
import ArrowLeft01Icon from "@hugeicons/core-free-icons/ArrowLeft01Icon";
import ArrowRight01Icon from "@hugeicons/core-free-icons/ArrowRight01Icon";
import BarChartIcon from "@hugeicons/core-free-icons/BarChartIcon";
import BotIcon from "@hugeicons/core-free-icons/BotIcon";
import BubbleChatAddIcon from "@hugeicons/core-free-icons/BubbleChatAddIcon";
import BubbleChatIcon from "@hugeicons/core-free-icons/BubbleChatIcon";
import Bug01Icon from "@hugeicons/core-free-icons/Bug01Icon";
import Cancel01Icon from "@hugeicons/core-free-icons/Cancel01Icon";
import CancelCircleIcon from "@hugeicons/core-free-icons/CancelCircleIcon";
import CheckListIcon from "@hugeicons/core-free-icons/CheckListIcon";
import CheckmarkCircle02Icon from "@hugeicons/core-free-icons/CheckmarkCircle02Icon";
import CircleIcon from "@hugeicons/core-free-icons/CircleIcon";
import ComputerTerminal01Icon from "@hugeicons/core-free-icons/ComputerTerminal01Icon";
import Copy01Icon from "@hugeicons/core-free-icons/Copy01Icon";
import Delete02Icon from "@hugeicons/core-free-icons/Delete02Icon";
import Download01Icon from "@hugeicons/core-free-icons/Download01Icon";
import Edit02Icon from "@hugeicons/core-free-icons/Edit02Icon";
import FilterHorizontalIcon from "@hugeicons/core-free-icons/FilterHorizontalIcon";
import Files01Icon from "@hugeicons/core-free-icons/Files01Icon";
import FilterIcon from "@hugeicons/core-free-icons/FilterIcon";
import FolderAddIcon from "@hugeicons/core-free-icons/FolderAddIcon";
import FolderExportIcon from "@hugeicons/core-free-icons/FolderExportIcon";
import FolderGitTwoIcon from "@hugeicons/core-free-icons/FolderGit2Icon";
import Folder02Icon from "@hugeicons/core-free-icons/Folder02Icon";
import FolderIcon from "@hugeicons/core-free-icons/Folder01Icon";
import FolderSyncIcon from "@hugeicons/core-free-icons/FolderSyncIcon";
import FolderUnknownIcon from "@hugeicons/core-free-icons/FolderUnknownIcon";
import HelpCircleIcon from "@hugeicons/core-free-icons/HelpCircleIcon";
import InboxIcon from "@hugeicons/core-free-icons/InboxIcon";
import Key01Icon from "@hugeicons/core-free-icons/Key01Icon";
import Home07Icon from "@hugeicons/core-free-icons/Home07Icon";
import InformationCircleIcon from "@hugeicons/core-free-icons/InformationCircleIcon";
import Loading03Icon from "@hugeicons/core-free-icons/Loading03Icon";
import LockOpenIcon from "@hugeicons/core-free-icons/LockOpenIcon";
import MessageQuestionIcon from "@hugeicons/core-free-icons/MessageQuestionIcon";
import MoreHorizontalIcon from "@hugeicons/core-free-icons/MoreHorizontalIcon";
import PackageIcon from "@hugeicons/core-free-icons/PackageIcon";
import RadioIcon from "@hugeicons/core-free-icons/RadioIcon";
import RefreshIcon from "@hugeicons/core-free-icons/RefreshIcon";
import Rocket01Icon from "@hugeicons/core-free-icons/Rocket01Icon";
import Search01Icon from "@hugeicons/core-free-icons/Search01Icon";
import Settings01Icon from "@hugeicons/core-free-icons/Settings01Icon";
import SidebarLeftIcon from "@hugeicons/core-free-icons/SidebarLeftIcon";
import SidebarRightIcon from "@hugeicons/core-free-icons/SidebarRightIcon";
import SidebarTopIcon from "@hugeicons/core-free-icons/SidebarTopIcon";
import SidebarBottomIcon from "@hugeicons/core-free-icons/SidebarBottomIcon";
import ArrowExpandIcon from "@hugeicons/core-free-icons/ArrowExpandIcon";
import ArrowShrinkIcon from "@hugeicons/core-free-icons/ArrowShrinkIcon";
import SlidersHorizontalIcon from "@hugeicons/core-free-icons/SlidersHorizontalIcon";
import SourceCodeIcon from "@hugeicons/core-free-icons/SourceCodeIcon";
import Target02Icon from "@hugeicons/core-free-icons/Target02Icon";
import TextWrapIcon from "@hugeicons/core-free-icons/TextWrapIcon";
import Tick02Icon from "@hugeicons/core-free-icons/Tick02Icon";
import ToolboxIcon from "@hugeicons/core-free-icons/ToolboxIcon";
import ToolCaseIcon from "@hugeicons/core-free-icons/ToolCaseIcon";
import UserAdd01Icon from "@hugeicons/core-free-icons/UserAdd01Icon";
import UnavailableIcon from "@hugeicons/core-free-icons/UnavailableIcon";
import Upload04Icon from "@hugeicons/core-free-icons/Upload04Icon";
import ViewIcon from "@hugeicons/core-free-icons/ViewIcon";
import WorkflowCircle03Icon from "@hugeicons/core-free-icons/WorkflowCircle03Icon";
import ZapIcon from "@hugeicons/core-free-icons/ZapIcon";
import SentIcon from "@hugeicons/core-free-icons/SentIcon";
import SquareIcon from "@hugeicons/core-free-icons/SquareIcon";
import Rotate01Icon from "@hugeicons/core-free-icons/Rotate01Icon";
import Sun03Icon from "@hugeicons/core-free-icons/Sun03Icon";
import Moon02Icon from "@hugeicons/core-free-icons/Moon02Icon";
import GitBranchIcon from "@hugeicons/core-free-icons/GitBranchIcon";
import Globe02Icon from "@hugeicons/core-free-icons/Globe02Icon";
import ComputerIcon from "@hugeicons/core-free-icons/ComputerIcon";
import { useSyncExternalStore } from "react";
import { cn } from "../lib/utils";
import {
  EXTENDED_ICON_NAMES,
  getAppIcon,
  getPluginAssetIcon,
  subscribeAppIcons,
  subscribePluginAssetIcons,
  type ExtendedIconName,
  getExtendedIcons,
  subscribeExtendedIcons,
} from "./icon-registry";

const KeyboardStrokeRoundedIcon: IconSvgElement = [
  [
    "rect",
    {
      x: "2",
      y: "5",
      width: "20",
      height: "14",
      rx: "3",
      stroke: "currentColor",
      strokeWidth: "1.5",
      key: "0",
    },
  ],
  [
    "path",
    {
      d: "M6 9.5H6.01M10 9.5H10.01M14 9.5H14.01M18 9.5H18.01M6 12.5H6.01M10 12.5H10.01M14 12.5H14.01M18 12.5H18.01M8 15.5H16",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeLinejoin: "round",
      strokeWidth: "1.75",
      key: "1",
    },
  ],
];

const PlusStrokeRoundedIcon: IconSvgElement = [
  [
    "path",
    {
      d: "M12 5V19M5 12H19",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeWidth: "1.5",
      key: "0",
    },
  ],
];

const SectionAddStrokeRoundedIcon: IconSvgElement = [
  [
    "path",
    {
      d: "M2 3.4C2 2.24173 2.24173 2 3.4 2H20.6C21.7583 2 22 2.24173 22 3.4V4.6C22 5.75827 21.7583 6 20.6 6H3.4C2.24173 6 2 5.75827 2 4.6V3.4Z",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeWidth: "1.5",
      key: "0",
    },
  ],
  [
    "path",
    {
      d: "M2 11.4C2 10.2417 2.24173 10 3.4 10H10.6C11.7583 10 12 10.2417 12 11.4V12.6C12 13.7583 11.7583 14 10.6 14H3.4C2.24173 14 2 13.7583 2 12.6V11.4Z",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeWidth: "1.5",
      key: "1",
    },
  ],
  [
    "path",
    {
      d: "M2 19.4C2 18.2417 2.24173 18 3.4 18H10.6C11.7583 18 12 18.2417 12 19.4V20.6C12 21.7583 11.7583 22 10.6 22H3.4C2.24173 22 2 21.7583 2 20.6V19.4Z",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeWidth: "1.5",
      key: "2",
    },
  ],
  [
    "path",
    {
      d: "M18 13V21M22 17H14",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeWidth: "1.5",
      key: "3",
    },
  ],
];

const SectionMoveStrokeRoundedIcon: IconSvgElement = [
  [
    "path",
    {
      d: "M2 3.4C2 2.24173 2.24173 2 3.4 2H20.6C21.7583 2 22 2.24173 22 3.4V4.6C22 5.75827 21.7583 6 20.6 6H3.4C2.24173 6 2 5.75827 2 4.6V3.4Z",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeWidth: "1.5",
      key: "0",
    },
  ],
  [
    "path",
    {
      d: "M2 11.4C2 10.2417 2.24173 10 3.4 10H10.6C11.7583 10 12 10.2417 12 11.4V12.6C12 13.7583 11.7583 14 10.6 14H3.4C2.24173 14 2 13.7583 2 12.6V11.4Z",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeWidth: "1.5",
      key: "1",
    },
  ],
  [
    "path",
    {
      d: "M2 19.4C2 18.2417 2.24173 18 3.4 18H10.6C11.7583 18 12 18.2417 12 19.4V20.6C12 21.7583 11.7583 22 10.6 22H3.4C2.24173 22 2 21.7583 2 20.6V19.4Z",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeWidth: "1.5",
      key: "2",
    },
  ],
  [
    "path",
    {
      d: "M14 17H22M19 14L22 17L19 20",
      stroke: "currentColor",
      strokeLinecap: "round",
      strokeLinejoin: "round",
      strokeWidth: "1.5",
      key: "3",
    },
  ],
];

const CORE_ICON_MAP = {
  // Dashboard, navigation and its device drawer must not load the feature catalog.
  AlignLeft: Menu02Icon,
  Github: GithubIcon,
  Lock: LockIcon,
  TimeSchedule: TimeScheduleIcon,
  AlertCircle: AlertCircleIcon,
  AlertTriangle: Alert02Icon,
  Archive: Archive03Icon,
  Bot: BotIcon,
  Bug: Bug01Icon,
  Check: Tick02Icon,
  AppWindow: AppWindowIcon,
  ArrowDown: ArrowDown01Icon,
  BarChart: BarChartIcon,
  ChartColumn: BarChartIcon,
  ChevronDown: ArrowDown01Icon,
  ChevronsDown: ArrowDown02Icon,
  ChevronsUp: ArrowUp02Icon,
  ChevronLeft: ArrowLeft01Icon,
  ChevronRight: ArrowRight01Icon,
  Circle: CircleIcon,
  CircleCheck: CheckmarkCircle02Icon,
  CircleQuestion: HelpCircleIcon,
  CircleX: CancelCircleIcon,
  ClosePluginPane: Cancel01Icon,
  CloseThreadPane: Cancel01Icon,
  Code: SourceCodeIcon,
  ComputerTerminal01: ComputerTerminal01Icon,
  Copy: Copy01Icon,
  Download: Download01Icon,
  Edit: Edit02Icon,
  Eye: ViewIcon,
  Files: Files01Icon,
  Filter: FilterIcon,
  FilterHorizontal: FilterHorizontalIcon,
  Folder: FolderIcon,
  FolderExport: FolderExportIcon,
  FolderGit: FolderGitTwoIcon,
  FolderPlus: FolderAddIcon,
  FolderSync: FolderSyncIcon,
  FolderUnknown: FolderUnknownIcon,
  GitBranch: GitBranchIcon,
  Folder02: Folder02Icon,
  Pin: PinIcon,
  Home: Home07Icon,
  Info: InformationCircleIcon,
  Inbox: InboxIcon,
  Key: Key01Icon,
  Keyboard: KeyboardStrokeRoundedIcon,
  ListTodo: CheckListIcon,
  Loading: Loading03Icon,
  LockOpen: LockOpenIcon,
  MessageQuestion: MessageQuestionIcon,
  MessageCirclePlus: BubbleChatAddIcon,
  MessageSquarePlus: BubbleChatAddIcon,
  MessageSquare: BubbleChatIcon,
  MoreHorizontal: MoreHorizontalIcon,
  Package: PackageIcon,
  PanelLeft: SidebarLeftIcon,
  PanelRight: SidebarRightIcon,
  PanelTop: SidebarTopIcon,
  PanelBottom: SidebarBottomIcon,
  Maximize: ArrowExpandIcon,
  Minimize: ArrowShrinkIcon,
  Radio: RadioIcon,
  Refresh: RefreshIcon,
  Rocket: Rocket01Icon,
  Search: Search01Icon,
  SectionAdd: SectionAddStrokeRoundedIcon,
  Plus: PlusStrokeRoundedIcon,
  SectionMove: SectionMoveStrokeRoundedIcon,
  Settings: Settings01Icon,
  SlidersHorizontal: SlidersHorizontalIcon,
  Spinner: Loading03Icon,
  Target: Target02Icon,
  Terminal: ComputerTerminal01Icon,
  TextWrap: TextWrapIcon,
  Toolbox: ToolboxIcon,
  ToolCase: ToolCaseIcon,
  Trash2: Delete02Icon,
  Unavailable: UnavailableIcon,
  Upload: Upload04Icon,
  UserRoundPlus: UserAdd01Icon,
  Workflow: WorkflowCircle03Icon,
  Sun: Sun03Icon,
  Moon: Moon02Icon,
  Globe: Globe02Icon,
  Monitor: ComputerIcon,
  X: Cancel01Icon,
  Zap: ZapIcon,
  Send: SentIcon,
  Square: SquareIcon,
  RotateCcw: Rotate01Icon,
} as const satisfies Record<string, IconSvgElement>;

type CoreIconName = keyof typeof CORE_ICON_MAP;

export type BuiltinIconName = CoreIconName | ExtendedIconName;
export type IconName = string;

const CORE_ICON_NAMES = Object.keys(CORE_ICON_MAP) as readonly CoreIconName[];

export const ICON_NAMES: readonly BuiltinIconName[] = [
  ...CORE_ICON_NAMES,
  ...EXTENDED_ICON_NAMES,
];

const CORE_ICON_LOOKUP: Readonly<Record<string, IconSvgElement | undefined>> =
  CORE_ICON_MAP;

/* Unified Veynode Lucide icon layer: keeps every existing icon name valid while
 * rendering consistent crisp Lucide strokes across sidebars, toolbars, cards, and dialogs. */
const LUCIDE_ICON_LOOKUP: Readonly<Record<string, LucideIcon | undefined>> = {
  AlertCircle: LucideAlertCircle,
  AlertTriangle: LucideAlertTriangle,
  Archive: LucideArchive,
  BarChart: LucideBarChart3,
  Bot: LucideBot,
  Bug: LucideBug,
  ChartColumn: LucideBarChart3,
  Check: LucideCheck,
  ChevronDown: LucideChevronDown,
  ChevronLeft: LucideChevronLeft,
  ChevronRight: LucideChevronRight,
  ChevronUp: LucideChevronUp,
  ChevronsDown: LucideChevronsDown,
  ChevronsUp: LucideChevronsUp,
  Circle: LucideCircle,
  CircleCheck: LucideCheckCircle2,
  CircleQuestion: LucideHelpCircle,
  CircleX: LucideXCircle,
  Clock: LucideClock,
  ClosePluginPane: LucideX,
  CloseThreadPane: LucideX,
  Code: LucideCode2,
  ComputerTerminal01: LucideTerminal,
  Copy: LucideCopy,
  Download: LucideDownload,
  Edit: LucidePencil,
  Eye: LucideEye,
  Files: LucideFiles,
  Filter: LucideFilter,
  FilterHorizontal: LucideSlidersHorizontal,
  Folder: LucideFolder,
  Folder02: LucideFolder,
  FolderGit: LucideFolderGit2,
  FolderPlus: LucideFolderPlus,
  FolderSync: LucideFolderSync,
  GitBranch: LucideGitBranch,
  Globe: LucideGlobe,
  GridView: LucideLayoutGrid,
  Home: LucideHome,
  Inbox: LucideInbox,
  Info: LucideInfo,
  Key: LucideKeyRound,
  Keyboard: LucideKeyboard,
  ListTodo: LucideListTodo,
  ListView: LucideList,
  Loading: LucideLoader2,
  Lock: LucideLock,
  LockOpen: LucideLockOpen,
  Maximize: LucideMaximize2,
  MessageCirclePlus: LucideMessageSquarePlus,
  MessageQuestion: LucideHelpCircle,
  MessageSquare: LucideMessageSquare,
  MessageSquarePlus: LucideMessageSquarePlus,
  Minimize: LucideMinimize2,
  Monitor: LucideMonitor,
  Moon: LucideMoon,
  MoreHorizontal: LucideMoreHorizontal,
  Package: LucidePackage,
  PanelBottom: LucidePanelBottom,
  PanelLeft: LucidePanelLeft,
  PanelRight: LucidePanelRight,
  PanelTop: LucidePanelTop,
  Pin: LucidePin,
  Plus: LucidePlus,
  Radio: LucideRadio,
  Refresh: LucideRefreshCw,
  Rocket: LucideRocket,
  RotateCcw: LucideRotateCcw,
  Search: LucideSearch,
  Send: LucideSend,
  Settings: LucideSettings,
  SlidersHorizontal: LucideSlidersHorizontal,
  Spinner: LucideLoader2,
  Square: LucideSquare,
  Sun: LucideSun,
  Target: LucideTarget,
  Terminal: LucideTerminal,
  TextWrap: LucideWrapText,
  TimeSchedule: LucideClock,
  Trash2: LucideTrash2,
  Unavailable: LucideBan,
  Upload: LucideUpload,
  UserRoundPlus: LucideUserPlus,
  Workflow: LucideWorkflow,
  X: LucideX,
  Zap: LucideZap,
};

let extendedIconsLoad: Promise<void> | null = null;

export function preloadExtendedIcons(): Promise<void> {
  if (getExtendedIcons() !== null) return Promise.resolve();
  extendedIconsLoad ??= import("./icon-extended").then(
    () => undefined,
    (error: unknown) => {
      extendedIconsLoad = null;
      throw error;
    },
  );
  return extendedIconsLoad;
}

const EMPTY_ICON: IconSvgElement = [];

export interface IconProps {
  name: IconName;
  fallback?: string;
  className?: string;
  style?: CSSProperties;
  "aria-hidden"?: boolean | "true" | "false";
  "aria-label"?: string;
}

const ICON_NAME_SET: ReadonlySet<string> = new Set(ICON_NAMES);
const IconAncestors = createContext<readonly string[]>([]);

export function isBuiltinIconName(name: string): name is BuiltinIconName {
  return ICON_NAME_SET.has(name);
}

class IconErrorBoundary extends Component<
  { children: ReactNode; fallback: ReactNode },
  { failed: boolean }
> {
  state = { failed: false };

  static getDerivedStateFromError() {
    return { failed: true };
  }

  render() {
    return this.state.failed ? this.props.fallback : this.props.children;
  }
}

export function Icon({ name, fallback = "Zap", ...props }: IconProps) {
  const ancestors = useContext(IconAncestors);
  const custom = useSyncExternalStore(
    subscribeAppIcons,
    () => getAppIcon(name),
    () => getAppIcon(name),
  );
  const fallbackCustom = useSyncExternalStore(
    subscribeAppIcons,
    () => getAppIcon(fallback),
    () => getAppIcon(fallback),
  );
  const asset = useSyncExternalStore(
    subscribePluginAssetIcons,
    () => getPluginAssetIcon(name),
    () => getPluginAssetIcon(name),
  );
  const fallbackAsset = useSyncExternalStore(
    subscribePluginAssetIcons,
    () => getPluginAssetIcon(fallback),
    () => getPluginAssetIcon(fallback),
  );
  const requestedExists =
    custom !== undefined || isBuiltinIconName(name) || asset !== undefined;
  const resolved = requestedExists ? name : fallback;
  const definition = requestedExists ? custom : fallbackCustom;
  const resolvedAsset = requestedExists ? asset : fallbackAsset;
  const CustomIcon = definition?.component;
  if (ancestors.includes(resolved)) {
    return (
      <BuiltinIcon
        name={isBuiltinIconName(resolved) ? resolved : "Zap"}
        {...props}
      />
    );
  }
  if (CustomIcon !== undefined && definition !== undefined) {
    return (
      <IconAncestors.Provider value={[...ancestors, resolved]}>
        <IconErrorBoundary
          key={definition.key}
          fallback={<BuiltinIcon name="Zap" {...props} />}
        >
          <span
            className={cn("inline-flex size-6 shrink-0", props.className)}
            style={props.style}
            aria-hidden={props["aria-hidden"]}
            aria-label={props["aria-label"]}
            role={props["aria-label"] ? "img" : undefined}
            data-icon={resolved}
            data-icon-root=""
          >
            <CustomIcon className="size-full" />
          </span>
        </IconErrorBoundary>
      </IconAncestors.Provider>
    );
  }
  if (CustomIcon === undefined && resolvedAsset !== undefined) {
    return (
      <PluginAssetIcon url={resolvedAsset} resolved={resolved} {...props} />
    );
  }
  return (
    <BuiltinIcon
      name={isBuiltinIconName(resolved) ? resolved : "Zap"}
      {...props}
    />
  );
}

function PluginAssetIcon({
  url,
  resolved,
  className,
  style,
  "aria-hidden": ariaHidden,
  "aria-label": ariaLabel,
}: Omit<IconProps, "name" | "fallback"> & {
  url: string;
  resolved: string;
}) {
  const image = `url("${url.replace(/["\\]/gu, "\\$&")}")`;
  return (
    <span
      className={cn("inline-block size-6 shrink-0", className)}
      style={{
        ...style,
        backgroundColor: "currentColor",
        maskImage: image,
        maskPosition: "center",
        maskRepeat: "no-repeat",
        maskSize: "contain",
        WebkitMaskImage: image,
        WebkitMaskPosition: "center",
        WebkitMaskRepeat: "no-repeat",
        WebkitMaskSize: "contain",
      }}
      aria-hidden={ariaHidden}
      aria-label={ariaLabel}
      role={ariaLabel ? "img" : undefined}
      data-icon={resolved}
      data-icon-root=""
      data-plugin-icon-asset={url}
    />
  );
}

function BuiltinIcon({
  name,
  className,
  style,
  "aria-hidden": ariaHidden,
  "aria-label": ariaLabel,
}: IconProps) {
  const LucideComp = LUCIDE_ICON_LOOKUP[name];
  if (LucideComp !== undefined) {
    return (
      <LucideComp
        strokeWidth={1.75}
        className={cn("size-4 shrink-0", className)}
        style={style}
        aria-hidden={ariaHidden}
        aria-label={ariaLabel}
        data-icon={name}
        data-icon-root=""
      />
    );
  }
  const coreIcon = CORE_ICON_LOOKUP[name];
  if (coreIcon !== undefined) {
    return (
      <HugeiconsIcon
        icon={coreIcon}
        className={cn(className)}
        style={style}
        aria-hidden={ariaHidden}
        aria-label={ariaLabel}
        data-icon={name}
        data-icon-root=""
      />
    );
  }
  return (
    <ExtendedIcon
      name={name}
      className={className}
      style={style}
      aria-hidden={ariaHidden}
      aria-label={ariaLabel}
    />
  );
}

function ExtendedIcon({
  name,
  className,
  style,
  "aria-hidden": ariaHidden,
  "aria-label": ariaLabel,
}: IconProps) {
  const extendedIcons: Readonly<
    Record<string, IconSvgElement | undefined>
  > | null = useSyncExternalStore(
    subscribeExtendedIcons,
    getExtendedIcons,
    getExtendedIcons,
  );
  const icon = extendedIcons?.[name];
  if (icon === undefined) {
    void preloadExtendedIcons().catch(() => undefined);
  }
  return (
    <HugeiconsIcon
      icon={icon ?? EMPTY_ICON}
      className={cn(className)}
      style={style}
      aria-hidden={ariaHidden}
      aria-label={ariaLabel}
      data-icon={name}
      data-icon-root=""
      data-icon-pending={icon === undefined ? "" : undefined}
    />
  );
}
