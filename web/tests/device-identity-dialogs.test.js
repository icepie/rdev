// @vitest-environment jsdom
import { act, createElement } from "react";
import { createRoot } from "react-dom/client";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import { DeviceRenameDialog } from "../ui/components/device-rename-dialog";
import { DeviceOfflineDialog } from "../ui/components/device-offline-dialog";
import { DeviceIdentitiesDialog } from "../ui/components/device-identities-dialog";
import { apiFetch, apiJSON } from "../ui/lib/api";

vi.mock("../ui/lib/api", async (importOriginal) => {
  const actual = await importOriginal();
  const apiFetchMock = vi.fn();
  const apiJSONMock = vi.fn();
  return {
    ...actual,
    apiFetch: apiFetchMock,
    apiJSON: apiJSONMock,
    fetchIdentitySnapshot: (...args) => apiJSONMock("/api/identity", ...args),
    renameDeviceIdentity: async (payload) => {
      const body = { deviceIdentity: payload.deviceIdentity };
      if (payload.newClientId !== undefined) body.newClientId = payload.newClientId;
      if (payload.newDisplayName !== undefined) body.newDisplayName = payload.newDisplayName;
      const res = await apiFetchMock("/api/identity/rename", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(body),
      });
      if (!res.ok) throw new actual.IdentityAPIError(res.status, await res.text());
    },
    offlineDeviceIdentity: async (deviceIdentity) => {
      const res = await apiFetchMock("/api/identity/offline", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ deviceIdentity }),
      });
      if (!res.ok) throw new actual.IdentityAPIError(res.status, await res.text());
    },
    revokeDeviceIdentity: async (deviceIdentity) => {
      const res = await apiFetchMock("/api/identity/revoke", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ deviceIdentity }),
      });
      if (!res.ok) throw new actual.IdentityAPIError(res.status, await res.text());
    },
  };
});
vi.mock("../ui/lib/i18n", () => ({ useI18n: () => ({ t: (key) => key, lang: "en" }) }));
vi.mock("../ui/components/icon", () => ({ Icon: () => null }));
vi.mock("../ui/components/dialog", () => {
  const Box = ({ children }) => children;
  return {
    Dialog: ({ open, children }) => (open ? children : null),
    DialogHeader: Box,
    DialogFooter: Box,
    DialogContent: Box,
    DialogDescription: Box,
    DialogTitle: Box,
  };
});

const IDENTITY = "a".repeat(64);
const IDENTITY_2 = "b".repeat(64);
const IDENTITY_3 = "c".repeat(64);

let host;
let root;

beforeEach(() => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  host = document.createElement("div");
  document.body.append(host);
  root = createRoot(host);
  apiFetch.mockReset().mockResolvedValue(new Response(null, { status: 204 }));
  apiJSON.mockReset();
});

afterEach(async () => {
  await act(async () => root.unmount());
  host.remove();
  delete globalThis.IS_REACT_ACT_ENVIRONMENT;
});

const setInput = async (selector, value) => {
  const el = host.querySelector(selector);
  expect(el).toBeTruthy();
  await act(async () => {
    Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(el, value);
    el.dispatchEvent(new Event("input", { bubbles: true }));
  });
};

const findButton = (text) =>
  [...host.querySelectorAll("button")].find((el) => el.textContent.trim().includes(text));

it("DeviceRenameDialog updates display name or client ID independently and handles conflicts", async () => {
  const onClose = vi.fn();
  const onRenamed = vi.fn();
  await act(async () =>
    root.render(
      createElement(DeviceRenameDialog, {
        target: { id: "rdev-old", displayName: "Old Mac", deviceIdentity: IDENTITY, online: true },
        onClose,
        onRenamed,
      }),
    ),
  );

  expect(findButton("device.renameSave").disabled).toBe(true);

  await setInput("#rdev-device-display-name", "Office Mac");
  expect(findButton("device.renameSave").disabled).toBe(false);
  await act(async () => findButton("device.renameSave").click());

  expect(apiFetch).toHaveBeenCalledWith(
    "/api/identity/rename",
    expect.objectContaining({
      method: "POST",
      body: JSON.stringify({ deviceIdentity: IDENTITY, newDisplayName: "Office Mac" }),
    }),
  );
  expect(onRenamed).toHaveBeenCalledWith({
    deviceIdentity: IDENTITY,
    oldClientId: "rdev-old",
    newClientId: "rdev-old",
    newDisplayName: "Office Mac",
  });
  expect(onClose).toHaveBeenCalledOnce();

  // Conflict keeps dialog open and renders localized alert
  apiFetch.mockReset().mockResolvedValueOnce(new Response("client ID already in use", { status: 409 }));
  onClose.mockReset();
  await act(async () =>
    root.render(
      createElement(DeviceRenameDialog, {
        target: { id: "rdev-old", displayName: "Old Mac", deviceIdentity: IDENTITY, online: true },
        onClose,
      }),
    ),
  );
  await setInput("#rdev-device-client-id", "invalid/id");
  expect(findButton("device.renameSave").disabled).toBe(true);
  await setInput("#rdev-device-client-id", "taken-box");
  expect(findButton("device.renameSave").disabled).toBe(false);
  await act(async () => findButton("device.renameSave").click());

  expect(apiFetch).toHaveBeenCalledWith(
    "/api/identity/rename",
    expect.objectContaining({
      body: JSON.stringify({ deviceIdentity: IDENTITY, newClientId: "taken-box" }),
    }),
  );
  expect(onClose).not.toHaveBeenCalled();
  expect(host.querySelector('[role="alert"]').textContent).toBe("device.renameConflict");
});

it("DeviceRenameDialog supports clearing display name override", async () => {
  const onClose = vi.fn();
  await act(async () =>
    root.render(
      createElement(DeviceRenameDialog, {
        target: { id: "box-1", displayName: "Custom Name", deviceIdentity: IDENTITY, online: true },
        onClose,
      }),
    ),
  );
  await act(async () => findButton("device.resetDisplayName").click());
  await act(async () => findButton("device.renameSave").click());

  expect(apiFetch).toHaveBeenCalledWith(
    "/api/identity/rename",
    expect.objectContaining({
      body: JSON.stringify({ deviceIdentity: IDENTITY, newDisplayName: "" }),
    }),
  );
  expect(onClose).toHaveBeenCalledOnce();
});

it("DeviceOfflineDialog supports temporary disconnect and permanent revocation", async () => {
  const onClose = vi.fn();
  const onCompleted = vi.fn();
  await act(async () =>
    root.render(
      createElement(DeviceOfflineDialog, {
        target: { id: "box-1", displayName: "Box 1", deviceIdentity: IDENTITY, online: true },
        onClose,
        onCompleted,
      }),
    ),
  );

  await act(async () => findButton("device.offlineConfirm").click());
  expect(apiFetch).toHaveBeenCalledWith(
    "/api/identity/offline",
    expect.objectContaining({
      method: "POST",
      body: JSON.stringify({ deviceIdentity: IDENTITY }),
    }),
  );
  expect(onCompleted).toHaveBeenCalledWith({
    deviceIdentity: IDENTITY,
    id: "box-1",
    displayName: "Box 1",
    mode: "offline",
  });

  // Switch to permanent revoke
  apiFetch.mockReset().mockResolvedValueOnce(new Response(null, { status: 204 }));
  onCompleted.mockReset();
  await act(async () =>
    root.render(
      createElement(DeviceOfflineDialog, {
        target: { id: "box-1", displayName: "Box 1", deviceIdentity: IDENTITY, online: true },
        onClose,
        onCompleted,
      }),
    ),
  );
  await act(async () => findButton("device.offlineModeRevoke").click());
  await act(async () => findButton("device.revokeConfirm").click());
  expect(apiFetch).toHaveBeenCalledWith(
    "/api/identity/revoke",
    expect.objectContaining({
      method: "POST",
      body: JSON.stringify({ deviceIdentity: IDENTITY }),
    }),
  );
  expect(onCompleted).toHaveBeenCalledWith({
    deviceIdentity: IDENTITY,
    id: "box-1",
    displayName: "Box 1",
    mode: "revoke",
  });

  // Offline target only shows revoke mode
  await act(async () =>
    root.render(
      createElement(DeviceOfflineDialog, {
        target: { id: "box-2", deviceIdentity: IDENTITY_2, online: false },
        onClose,
      }),
    ),
  );
  expect(findButton("device.offlineModeTemporary")).toBeUndefined();
  expect(findButton("device.revokeConfirm")).toBeTruthy();
});

it("DeviceIdentitiesDialog lists registered devices and triggers rename/offline callbacks", async () => {
  apiJSON.mockResolvedValueOnce({
    devices: [
      { identity: IDENTITY, clientId: "online-box", displayName: "", revoked: false, createdAt: "2026-01-01T00:00:00Z" },
      { identity: IDENTITY_2, clientId: "offline-box", displayName: "", revoked: false, createdAt: "2026-01-01T00:00:00Z" },
      { identity: IDENTITY_3, clientId: "revoked-box", displayName: "", revoked: true, createdAt: "2026-01-01T00:00:00Z" },
    ],
    audit: [],
    health: { durable: true, persistenceFault: false, initialized: true },
    openMode: false,
  });
  const onSelectRename = vi.fn();
  const onSelectOffline = vi.fn();
  await act(async () =>
    root.render(
      createElement(DeviceIdentitiesDialog, {
        open: true,
        onClose: vi.fn(),
        onlineDevices: new Map([[IDENTITY, { id: "online-box", displayName: "Live Studio Mac", hasPassword: false, connectedAt: "2026-01-01T00:00:00Z" }]]),
        onSelectRename,
        onSelectOffline,
      }),
    ),
  );

  // Live online device shows its live display name even when registry override is empty
  expect(host.textContent).toContain("Live Studio Mac");

  // Filter to offline devices and click Rename
  await act(async () => findButton("common.offline").click());
  expect(host.textContent).toContain("offline-box");
  expect(host.textContent).not.toContain("online-box");
  expect(host.textContent).not.toContain("revoked-box");

  await act(async () => findButton("device.rename").click());
  expect(onSelectRename).toHaveBeenCalledWith({
    id: "offline-box",
    displayName: "",
    deviceIdentity: IDENTITY_2,
    online: false,
  });

  await act(async () => findButton("device.revoke").click());
  expect(onSelectOffline).toHaveBeenCalledWith(
    {
      id: "offline-box",
      displayName: "",
      deviceIdentity: IDENTITY_2,
      online: false,
    },
    "revoke",
  );
});
