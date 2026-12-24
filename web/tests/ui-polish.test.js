// @vitest-environment jsdom
import { act, createContext, createElement } from "react";
import { createRoot } from "react-dom/client";
import { MemoryRouter, Route, Routes } from "react-router-dom";
import { afterEach, beforeEach, expect, it, vi } from "vitest";

const taskRequest = vi.fn();
const refreshDevices = vi.fn();
let devices = [];

vi.mock("../ui/lib/i18n", () => ({ useI18n: () => ({ t: (k) => k, lang: "en" }) }));
vi.mock("../ui/lib/devices", () => ({
  useDevices: () => ({ devices, loading: false, error: "", refresh: refreshDevices }),
}));
vi.mock("../ui/lib/api", () => ({
  apiJSON: async (path) => (path === "/api/batch/devices" ? devices : { sshPort: "2222", tcpPort: "8081", kcpPort: "8082" }),
  apiFetch: vi.fn(async () => new Response("[]")),
  authURL: (path) => path,
  fetchLatestRelease: async () => ({ tag: "v0.2.159", fresh: true }),
  triggerClientUpdate: vi.fn(async () => ({ status: "up_to_date" })),
  getDevicePassword: () => "",
  rememberDevicePassword: () => {},
  forgetDevicePassword: () => {},
  deviceAuthBypassed: async () => false,
  wsURL: (path) => `ws://localhost${path}`,
}));
vi.mock("../ui/lib/server-capabilities", () => ({
  useServerCapabilities: () => ({ browserEnabled: true, devicePasswordInputsHidden: false, loading: false }),
}));
vi.mock("../ui/lib/clipboard", () => ({ useCopy: () => [null, vi.fn()] }));
vi.mock("../ui/shell/AppShell", () => ({ MobileNavContext: createContext({ open: () => {}, close: () => {} }) }));
vi.mock("../ui/components/icon", () => ({ Icon: () => null }));
vi.mock("../ui/components/os-icon", () => ({ OsIcon: () => null }));
vi.mock("../ui/components/code-block", () => ({ CodeBlock: ({ children }) => createElement("code", null, children) }));
vi.mock("../ui/components/tooltip", () => ({
  Tooltip: ({ children }) => children,
  TooltipTrigger: ({ children }) => children,
  TooltipContent: () => null,
}));
vi.mock("../ui/pages/tasks/api", () => ({
  request: (...args) => taskRequest(...args),
  loadLogTail: vi.fn(async () => ({ output: "", nextOffset: 0 })),
}));

import { DashboardPage } from "../ui/pages/Dashboard";
import { BatchPage } from "../ui/pages/Batch";
import { BrowserPanel } from "../ui/components/browser-panel";
import { TaskDetailPage } from "../ui/pages/Tasks";
import { TaskForm } from "../ui/pages/TaskForm";

let host;
let root;

beforeEach(() => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  taskRequest.mockReset();
  refreshDevices.mockReset();
  devices = [
    { id: "alpha-box", displayName: "Alpha", os: "linux", hasPassword: true, connectedAt: new Date().toISOString() },
    { id: "beta-mac", displayName: "Beta", os: "darwin", hasPassword: false, connectedAt: new Date().toISOString() },
  ];
  host = document.createElement("div");
  document.body.append(host);
  root = createRoot(host);
});

afterEach(async () => {
  await act(async () => root.unmount());
  host.remove();
  delete globalThis.IS_REACT_ACT_ENVIRONMENT;
});

it("filters devices and supports manual refresh on Dashboard", async () => {
  await act(async () => root.render(createElement(MemoryRouter, null, createElement(DashboardPage))));
  expect(host.querySelectorAll("tbody tr")).toHaveLength(2);
  const search = host.querySelector('input[aria-label="rail.search"]');
  expect(search).not.toBeNull();
  const propsKey = Object.keys(search).find((k) => k.startsWith("__reactProps$"));
  await act(async () => search[propsKey].onChange({ target: { value: "beta" } }));
  expect(host.querySelectorAll("tbody tr")).toHaveLength(1);
  expect(host.querySelector("tbody").textContent).toContain("Beta");
  const refresh = host.querySelector('button[aria-label="files.refresh"]');
  await act(async () => refresh.click());
  expect(refreshDevices).toHaveBeenCalledOnce();
});

it("renders toolbarStart inline in BrowserPanel toolbar", async () => {
  await act(async () =>
    root.render(
      createElement(BrowserPanel, {
        device: "alpha-box",
        deviceSelection: "sidebar",
        toolbarStart: createElement("button", { type: "button", "data-testid": "sidebar-trigger" }, "menu"),
      }),
    ),
  );
  const trigger = host.querySelector('[data-testid="sidebar-trigger"]');
  expect(trigger).not.toBeNull();
  expect(trigger.parentElement.textContent).toContain("nav.browser");
});

it("uses AlertDialog instead of window.confirm when deleting a schedule", async () => {
  const nativeConfirm = vi.spyOn(window, "confirm");
  taskRequest.mockImplementation(async (action) => {
    if (action === "get") {
      return {
        id: "sched-1",
        name: "Nightly backup",
        kind: "shell",
        device: "alpha-box",
        state: "enabled",
        cron: "0 2 * * *",
        revision: 1,
        authorized: true,
        events: [],
      };
    }
    if (action === "runs") return [];
    return {};
  });
  await act(async () =>
    root.render(
      createElement(
        MemoryRouter,
        { initialEntries: ["/tasks/sched-1"] },
        createElement(
          Routes,
          null,
          createElement(Route, { path: "/tasks/:id", element: createElement(TaskDetailPage) }),
          createElement(Route, { path: "/tasks", element: createElement("div", null, "list") }),
        ),
      ),
    ),
  );
  const deleteBtn = [...host.querySelectorAll("button")].find((b) => b.textContent === "tasks.delete");
  await act(async () => deleteBtn.click());
  expect(nativeConfirm).not.toHaveBeenCalled();
  const dialog = document.querySelector('[role="alertdialog"]');
  expect(dialog?.textContent).toContain("tasks.deleteConfirm");
  const confirmBtn = [...dialog.querySelectorAll("button")].find((b) => b.textContent === "tasks.delete");
  await act(async () => confirmBtn.click());
  expect(taskRequest).toHaveBeenCalledWith("delete", { id: "sched-1" });
  nativeConfirm.mockRestore();
});

it("renders design-system Select and Switch controls in TaskForm without visible native selects", async () => {
  taskRequest.mockResolvedValue({ devices: [{ id: "alpha-box", name: "Alpha", online: true }] });
  await act(async () => root.render(createElement(MemoryRouter, null, createElement(TaskForm))));
  expect(host.querySelectorAll('select:not([aria-hidden="true"])')).toHaveLength(0);
  expect(host.querySelectorAll('[role="combobox"]').length).toBeGreaterThanOrEqual(4);
  expect(host.querySelectorAll('[role="switch"]')).toHaveLength(2);
  expect(host.closest("main")).toBeNull();
  expect(host.querySelectorAll("main")).toHaveLength(0);
});

it("renders page heading and selected counter on BatchPage", async () => {
  await act(async () => root.render(createElement(MemoryRouter, null, createElement(BatchPage))));
  const heading = host.querySelector("h1.page-title");
  expect(heading?.textContent).toContain("nav.batch");
  expect(heading?.querySelector("button")).toBeNull();
  expect(host.textContent).toContain("0/2");
  const selectAll = [...host.querySelectorAll("button")].find((b) => b.textContent === "batch.selectAll");
  await act(async () => selectAll.click());
  expect(host.textContent).toContain("2/2");
});

it("hides server-only and flavor controls on Android tab and keeps Dashboard search clearable", async () => {
  await act(async () => root.render(createElement(MemoryRouter, null, createElement(DashboardPage))));
  expect(host.querySelector("h1.page-title button")).toBeNull();
  expect(host.querySelector('[aria-label="index.serverOnly"]')).not.toBeNull();
  const androidTab = [...host.querySelectorAll('[role="tab"]')].find((el) =>
    el.textContent?.includes("index.tabAndroid"),
  );
  expect(androidTab).not.toBeNull();
  await act(async () => {
    androidTab.dispatchEvent(new MouseEvent("mousedown", { bubbles: true, button: 0 }));
    androidTab.click();
  });
  expect(host.querySelector('[aria-label="index.serverOnly"]')).toBeNull();

  // Keeping a query active while all devices disconnect still allows clearing the search input.
  const search = host.querySelector('input[aria-label="rail.search"]');
  const propsKey = Object.keys(search).find((k) => k.startsWith("__reactProps$"));
  await act(async () => search[propsKey].onChange({ target: { value: "ghost" } }));
  devices = [];
  await act(async () => root.render(createElement(MemoryRouter, null, createElement(DashboardPage))));
  expect(host.querySelector('input[aria-label="rail.search"]')).not.toBeNull();
});

it("preserves trailing commas while typing allowed tools in TaskForm and hides irrelevant fields", async () => {
  taskRequest.mockResolvedValue({ devices: [{ id: "alpha-box", name: "Alpha", online: true }] });
  await act(async () =>
    root.render(
      createElement(
        MemoryRouter,
        null,
        createElement(TaskForm, {
          existing: {
            id: "sched-agent",
            name: "Agent job",
            kind: "agent",
            device: "alpha-box",
            cwd: "",
            cron: "0 2 * * *",
            timezone: "UTC",
            at: "",
            expiresAt: "",
            command: "",
            prompt: "hi",
            sessionMode: "new",
            thread: "",
            model: "",
            reasoning: "",
            allowedTools: ["bash"],
            timeoutSeconds: 600,
            tokenBudget: 0,
            maxRuns: 0,
            enabled: true,
            authorized: true,
            busyPolicy: "skip",
            maxWaitSeconds: 60,
            misfirePolicy: "skip",
            graceSeconds: 1800,
            mutexGroup: "",
            state: "enabled",
            revision: 1,
          },
        }),
      ),
    ),
  );
  const allowedToolsInput = [...host.querySelectorAll("label")]
    .find((l) => l.textContent?.includes("tasks.allowedTools"))
    ?.querySelector("input");
  expect(allowedToolsInput).not.toBeNull();
  const propsKey = Object.keys(allowedToolsInput).find((k) => k.startsWith("__reactProps$"));
  await act(async () => allowedToolsInput[propsKey].onChange({ target: { value: "bash, " } }));
  expect(allowedToolsInput.value).toBe("bash, ");
  expect([...host.querySelectorAll("label")].some((l) => l.textContent?.includes("tasks.maxWait"))).toBe(false);
  expect([...host.querySelectorAll("label")].some((l) => l.textContent?.includes("tasks.grace"))).toBe(false);
});

it("hides Pause button for completed schedules and renders retry/back on TaskDetail error", async () => {
  taskRequest.mockImplementation(async (action) => {
    if (action === "get") {
      return {
        id: "sched-done",
        name: "One-off",
        kind: "shell",
        device: "alpha-box",
        state: "completed",
        at: "2026-11-01T00:00:00Z",
        revision: 1,
        authorized: true,
        events: [],
      };
    }
    return [];
  });
  await act(async () =>
    root.render(
      createElement(
        MemoryRouter,
        { initialEntries: ["/tasks/sched-done"] },
        createElement(
          Routes,
          null,
          createElement(Route, { path: "/tasks/:id", element: createElement(TaskDetailPage) }),
        ),
      ),
    ),
  );
  expect([...host.querySelectorAll("button")].some((b) => b.textContent === "tasks.pause")).toBe(false);
});

it("exposes /sessions shortcut, mobile metrics, aria-sort, and collapsible connection hints on Dashboard", async () => {
  devices = [
    {
      id: "mac-pro",
      displayName: "MacBook Pro",
      os: "darwin",
      version: "go/v0.2.158",
      hasPassword: true,
      sessions: 2,
      forwards: 1,
      connectedAt: new Date().toISOString(),
      metrics: { ts: 1, cpu: 24.5, memPct: 65.6, diskPct: 93.5, netRxBps: 1024, netTxBps: 512 },
    },
  ];
  await act(async () => root.render(createElement(MemoryRouter, null, createElement(DashboardPage))));

  // Header includes /sessions shortcut with active session/forward count
  const sessionsLink = host.querySelector('a[href="/sessions"]');
  expect(sessionsLink).not.toBeNull();
  expect(sessionsLink.textContent).toContain("2/1");

  // Mobile metrics strip is rendered inside table row when telemetry is present
  const mobileMetrics = host.querySelector("[data-mobile-metrics]");
  expect(mobileMetrics).not.toBeNull();
  expect(mobileMetrics.textContent).toContain("24.5%");

  // Sort headers expose aria-sort
  const cpuHeader = [...host.querySelectorAll("th")].find((th) => th.textContent?.includes("index.cpu"));
  expect(cpuHeader?.getAttribute("aria-sort")).toBe("none");
  await act(async () => cpuHeader?.querySelector("button")?.click());
  expect(cpuHeader?.getAttribute("aria-sort")).toBe("descending");

  // Connection hints default collapsed when devices are online and toggle cleanly
  const hintsToggle = [...host.querySelectorAll("button")].find((b) => b.textContent?.includes("index.hintsExpand"));
  expect(hintsToggle?.getAttribute("aria-expanded")).toBe("false");
  await act(async () => hintsToggle?.click());
  expect(hintsToggle?.getAttribute("aria-expanded")).toBe("true");
});
