// @vitest-environment jsdom
import { act, createElement } from "react";
import { createRoot } from "react-dom/client";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const triggerClientUpdate = vi.fn();

vi.mock("../ui/lib/api", () => ({
  triggerClientUpdate: (...args) => triggerClientUpdate(...args),
}));
vi.mock("../ui/lib/i18n", () => ({
  useI18n: () => ({ t: (key) => key, lang: "en" }),
}));
vi.mock("../ui/components/icon", () => ({ Icon: () => null }));
vi.mock("../ui/components/dialog", () => ({
  Dialog: ({ open, children }) => (open ? createElement("div", { role: "dialog" }, children) : null),
  DialogContent: ({ children }) => createElement("div", null, children),
  DialogHeader: ({ children }) => createElement("div", null, children),
  DialogTitle: ({ children }) => createElement("h2", null, children),
  DialogDescription: ({ children }) => createElement("p", null, children),
  DialogFooter: ({ children }) => createElement("div", null, children),
}));

import { DeviceSwitchFlavorDialog } from "../ui/components/device-switch-flavor-dialog";

describe("DeviceSwitchFlavorDialog", () => {
  let container;
  let root;

  beforeEach(() => {
    container = document.createElement("div");
    document.body.appendChild(container);
    root = createRoot(container);
    triggerClientUpdate.mockReset();
  });

  afterEach(async () => {
    await act(async () => {
      root.unmount();
    });
    container.remove();
  });

  const findButton = (text) =>
    Array.from(container.querySelectorAll("button")).find((btn) =>
      btn.textContent?.includes(text),
    );

  it("submits target flavor and invokes onSwitched on success", async () => {
    triggerClientUpdate.mockResolvedValue({
      status: "updating",
      currentVersion: "go/v0.2.204",
      targetVersion: "v0.2.204",
      targetFlavor: "rust",
      message: "switched client to rust (v0.2.204), restarting",
    });

    const onSwitched = vi.fn();
    const onClose = vi.fn();
    await act(async () => {
      root.render(
        createElement(DeviceSwitchFlavorDialog, {
          target: {
            id: "dev-1",
            displayName: "My Linux Box",
            os: "linux",
            version: "go/v0.2.204",
            hasPassword: false,
            connectedAt: "2027-01-01T00:00:00Z",
            canSelfUpdate: true,
            canSwitchFlavor: true,
            clientFlavor: "go",
            availableFlavors: ["go", "rust", "nx"],
          },
          latestReleaseTag: "v0.2.204",
          onClose,
          onSwitched,
        }),
      );
    });

    const confirmBtn = findButton("device.switchFlavorConfirm");
    expect(confirmBtn).toBeTruthy();
    expect(confirmBtn.disabled).toBe(false);

    await act(async () => {
      confirmBtn.click();
    });

    expect(triggerClientUpdate).toHaveBeenCalledWith("dev-1", "v0.2.204", undefined, "rust");
    expect(onSwitched).toHaveBeenCalledTimes(1);
    expect(onSwitched.mock.calls[0][1]).toBe("rust");
    expect(onClose).toHaveBeenCalledTimes(1);
  });

  it("blocks switching and offers update-first action on older clients", async () => {
    const onUpdateFirst = vi.fn();
    const onClose = vi.fn();
    await act(async () => {
      root.render(
        createElement(DeviceSwitchFlavorDialog, {
          target: {
            id: "dev-old",
            os: "linux",
            version: "go/v0.2.203",
            hasPassword: false,
            connectedAt: "2027-01-01T00:00:00Z",
            canSelfUpdate: true,
            canSwitchFlavor: false,
            clientFlavor: "go",
            availableFlavors: ["go", "rust"],
          },
          onClose,
          onUpdateFirst,
        }),
      );
    });

    const confirmBtn = findButton("device.switchFlavorConfirm");
    expect(confirmBtn.disabled).toBe(true);

    const updateBtn = findButton("device.switchFlavorUpdateFirst");
    expect(updateBtn).toBeTruthy();
    await act(async () => {
      updateBtn.click();
    });

    expect(onClose).toHaveBeenCalledTimes(1);
    expect(onUpdateFirst).toHaveBeenCalledTimes(1);
  });

  it("renders inline error when server/client rejects flavor switch", async () => {
    triggerClientUpdate.mockResolvedValue({
      status: "unsupported",
      message: "Rust client requires glibc and is unsupported on musl Linux",
    });

    await act(async () => {
      root.render(
        createElement(DeviceSwitchFlavorDialog, {
          target: {
            id: "istoreos",
            os: "linux",
            version: "go/v0.2.204",
            hasPassword: false,
            connectedAt: "2027-01-01T00:00:00Z",
            canSelfUpdate: true,
            canSwitchFlavor: true,
            clientFlavor: "go",
            availableFlavors: ["go", "rust"],
          },
          onClose: () => {},
        }),
      );
    });

    await act(async () => {
      findButton("device.switchFlavorConfirm").click();
    });

    expect(container.textContent).toContain("requires glibc");
  });
});
