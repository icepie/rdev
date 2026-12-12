// @vitest-environment jsdom
import { act, createElement } from "react";
import { createRoot } from "react-dom/client";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import { RegionDialog } from "../ui/components/region-dialog";
import { apiFetch } from "../ui/lib/api";

vi.mock("../ui/lib/api", () => ({ apiFetch: vi.fn() }));
vi.mock("../ui/lib/i18n", () => ({ useI18n: () => ({ t: key => key, lang: "en" }) }));
vi.mock("../ui/components/icon", () => ({ Icon: () => null }));
vi.mock("../ui/components/dialog", () => {
  const Box = ({ children }) => children;
  return { Dialog: Box, DialogHeader: Box, DialogFooter: Box, DialogContent: Box, DialogDescription: Box, DialogTitle: Box };
});
let host, root;
beforeEach(() => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  host = document.createElement("div");
  root = createRoot(host);
  apiFetch.mockReset().mockImplementation(async () => Response.json({ deviceId: "box", region: null }));
});
afterEach(async () => {
  await act(async () => root.unmount());
  delete globalThis.IS_REACT_ACT_ENVIRONMENT;
});

const button = text => [...host.querySelectorAll("button")].find(el => el.textContent.startsWith(text));
const sent = () => JSON.parse(apiFetch.mock.lastCall[1].body);
async function render(source, props = {}) {
  const target = { id: "box", region: { source, countryCode: "JP", label: "lab" } };
  await act(async () => root.render(createElement(RegionDialog, { target, onClose: vi.fn(), ...props })));
}

it("does not pin an automatic country when only the note changes", async () => {
  await render("geoip");
  expect(button("region.sourceAuto").getAttribute("aria-pressed")).toBe("true");
  const input = host.querySelector("#rdev-region-note");
  await act(async () => {
    Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(input, "new lab");
    input.dispatchEvent(new Event("input", { bubbles: true }));
  });
  await act(async () => button("region.save").click());
  expect(sent()).toMatchObject({ countryCode: "", label: "new lab" });
});

it("retains the note when returning to automatic detection, with separate clear-all", async () => {
  await render("manual");
  expect(button("Japan").getAttribute("aria-pressed")).toBe("true");
  await act(async () => button("region.sourceAuto").click());
  expect(apiFetch).not.toHaveBeenCalled();
  await act(async () => button("region.save").click());
  expect(sent()).toMatchObject({ countryCode: "", label: "lab" });
  await render("manual");
  await act(async () => button("region.clearAll").click());
  await act(async () => button("region.save").click());
  expect(sent()).toMatchObject({ countryCode: "", label: "" });
});

it("distinguishes a failed write from a committed change with uncertain durability", async () => {
  const onClose = vi.fn(), onSaved = vi.fn();
  await render("manual", { onClose, onSaved });
  const region = { countryCode: "JP", label: "lab", source: "manual" };
  apiFetch.mockResolvedValueOnce(new Response("failed to save region", { status: 500 }))
    .mockResolvedValueOnce(Response.json({
      deviceId: "box", region, error: "region_directory_sync_failed",
    }, { status: 500 }));
  await act(async () => button("region.save").click());
  expect(onSaved).not.toHaveBeenCalled();
  await act(async () => button("region.save").click());
  expect(onSaved).toHaveBeenCalledWith("box", region);
  expect(onClose).not.toHaveBeenCalled();
  expect(host.querySelector('[role="alert"]').textContent).toBe("region.syncFailed");
  await act(async () => button("region.save").click());
  expect(onClose).toHaveBeenCalledOnce();
});
