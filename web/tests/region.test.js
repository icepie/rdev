// @vitest-environment jsdom
import { act, createContext, createElement } from "react";
import { createRoot } from "react-dom/client";
import { MemoryRouter } from "react-router-dom";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import {
  formatRegionLabel,
  getAllRegionOptions,
  getRegionName,
  matchesRegionQuery,
  normalizeRegionCode,
} from "../ui/lib/regions";
import { CountryFlag } from "../ui/components/country-flag";

let devices = [];
const t = (key) => key;
vi.mock("../ui/lib/devices", () => ({
  useDevices: () => ({ devices, error: "", loading: false, refresh: vi.fn(), poll: vi.fn() }),
}));
vi.mock("../ui/lib/i18n", () => ({ useI18n: () => ({ t, lang: "zh" }) }));
vi.mock("../ui/lib/api", () => ({
  apiJSON: async () => ({ sshPort: "2222", tcpPort: "8081", kcpPort: "8082" }),
  apiFetch: vi.fn(),
  authURL: (path) => path,
  fetchLatestRelease: async () => ({ tag: "v0.2.169", fresh: true }),
  triggerClientUpdate: vi.fn(),
}));
vi.mock("../ui/lib/clipboard", () => ({ useCopy: () => [null, vi.fn()] }));
vi.mock("../ui/shell/AppShell", () => ({ MobileNavContext: createContext({ open: () => {} }) }));
vi.mock("../ui/components/icon", () => ({ Icon: () => null }));
vi.mock("../ui/components/os-icon", () => ({ OsIcon: () => null }));
vi.mock("../ui/components/code-block", () => ({
  CodeBlock: ({ children }) => createElement("code", null, children),
}));
vi.mock("../ui/components/tabs", () => ({
  Tabs: ({ children }) => children,
  TabsList: ({ children }) => children,
  TabsTrigger: ({ children }) => createElement("button", null, children),
  TabsContent: () => null,
}));
vi.mock("../ui/components/tooltip", () => ({
  Tooltip: ({ children }) => children,
  TooltipTrigger: ({ children }) => children,
  TooltipContent: () => null,
}));
vi.mock("../ui/components/dropdown-menu", () => ({
  DropdownMenu: ({ children }) => children,
  DropdownMenuTrigger: ({ children }) => children,
  DropdownMenuContent: ({ children }) => createElement("div", { role: "menu" }, children),
  DropdownMenuLabel: ({ children }) => createElement("div", null, children),
  DropdownMenuSeparator: () => createElement("hr"),
  DropdownMenuItem: ({ onSelect, children }) =>
    createElement("button", { role: "menuitem", onClick: onSelect }, children),
}));

import { DashboardPage } from "../ui/pages/Dashboard";

let host;
let root;

beforeEach(() => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  host = document.createElement("div");
  document.body.append(host);
  root = createRoot(host);
});

afterEach(async () => {
  await act(() => root.unmount());
  host.remove();
  delete globalThis.IS_REACT_ACT_ENVIRONMENT;
});

it("normalizes and translates region codes and matches search queries", () => {
  expect(normalizeRegionCode("cn")).toBe("CN");
  expect(normalizeRegionCode("lan")).toBe("LAN");
  expect(normalizeRegionCode("invalid")).toBe("");

  expect(getRegionName("CN", "zh")).toBe("中国");
  expect(getRegionName("HK", "zh")).toBe("香港");
  expect(getRegionName("LAN", "zh")).toBe("内网");
  expect(getRegionName("JP", "en")).toBe("Japan");
  expect(getAllRegionOptions().length).toBeGreaterThan(200);

  const region = { countryCode: "HK", label: "香港 CMI", source: "manual", ip: "1.2.3.4" };
  expect(formatRegionLabel(region, "zh")).toBe("香港 · 香港 CMI");
  expect(matchesRegionQuery(region, "hk")).toBe(true);
  expect(matchesRegionQuery(region, "香港")).toBe(true);
  expect(matchesRegionQuery(region, "cmi")).toBe(true);
  expect(matchesRegionQuery(region, "japan")).toBe(false);
});

it("renders SVG flag images for ISO codes and inline SVG for LAN", async () => {
  await act(() => {
    root.render(
      createElement(
        "div",
        null,
        createElement(CountryFlag, { code: "JP" }),
        createElement(CountryFlag, { code: "LAN" }),
        createElement(CountryFlag, { code: "" }),
      ),
    );
  });
  const img = host.querySelector("img");
  expect(img?.getAttribute("src")).toBe("/flags/jp.svg");
  expect(host.querySelectorAll("svg").length).toBe(1);
});

it("renders Nezha-style region filter bar on Dashboard and filters devices by region", async () => {
  const now = new Date().toISOString();
  devices = [
    { id: "bj-1", displayName: "Beijing", hasPassword: false, connectedAt: now, region: { countryCode: "CN", source: "geoip" } },
    { id: "sh-2", displayName: "Shanghai", hasPassword: false, connectedAt: now, region: { countryCode: "CN", label: "电信", source: "manual" } },
    { id: "tyo-1", displayName: "Tokyo", hasPassword: false, connectedAt: now, region: { countryCode: "JP", source: "geoip" } },
    { id: "nas-1", displayName: "Home NAS", hasPassword: false, connectedAt: now, region: { countryCode: "LAN", source: "lan" } },
  ];

  await act(() => {
    root.render(createElement(MemoryRouter, null, createElement(DashboardPage)));
  });

  const bar = host.querySelector("[data-region-filter-bar]");
  expect(bar).not.toBeNull();
  const buttons = [...bar.querySelectorAll("button")];
  expect(buttons.map((b) => b.textContent)).toEqual(["region.all4", "中国2", "日本1", "内网1"]);
  expect(host.querySelectorAll("tbody tr").length).toBe(4);

  // Filter to JP
  await act(() => {
    buttons[2].click();
  });
  const jpRows = [...host.querySelectorAll("tbody tr")];
  expect(jpRows.length).toBe(1);
  expect(jpRows[0].textContent).toContain("Tokyo");

  // Click JP again to clear filter
  await act(() => {
    buttons[2].click();
  });
  expect(host.querySelectorAll("tbody tr").length).toBe(4);
});
