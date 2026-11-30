// @vitest-environment jsdom
import { File as NativeFile } from "node:buffer";
import { createHash } from "node:crypto";
import { JSDOM } from "jsdom";
import { act, createElement, Profiler } from "react";
import { createRoot } from "react-dom/client";
import { MemoryRouter } from "react-router-dom";
import { expect, it, vi } from "vitest";

const fixtures = vi.hoisted(() => ({ devices: [{ id: "device-a", hasPassword: false }, { id: "device-b", hasPassword: false }] }));
vi.mock("../ui/lib/devices", () => ({ useDevices: () => fixtures }));
vi.mock("../ui/lib/api", () => ({
  wsURL: () => "ws://localhost/files", deviceAuthBypassed: async () => false,
  getDevicePassword: () => "fixture-password", rememberDevicePassword: () => {}, forgetDevicePassword: () => {},
}));
vi.mock("../ui/lib/i18n", () => ({ useI18n: () => ({ t: (key) => key }) }));
vi.mock("../ui/components/icon", () => ({ Icon: () => null }));
vi.mock("../ui/components/os-icon", () => ({ OsIcon: () => null }));
vi.mock("../ui/components/split-layout", () => ({ MobileSidebarTrigger: () => null,
  SplitPageShell: ({ children, ...props }) => { fixtures.shell = props; return children; } }));
vi.mock("../ui/components/device-rail", () => ({ DEVICE_DRAG_MIME: "device", DeviceDropTarget: ({ children }) => { fixtures.panes = children.props.panesRef; return children; } }));
import { FilesPage, FilesBrowser } from "../ui/pages/Files";
import { encodeFrame } from "../ui/lib/file-transfer-frame";

it.each([false, true])("isolates reconnect attempts and waits for device authentication (protected=%s)", async (protectedDevice) => {
  fixtures.devices[0].hasPassword = protectedDevice;
  const dom = new JSDOM('<div id="root"></div>', { url: "http://localhost/files", pretendToBeVisual: true });
  const sockets = [];
  class Socket {
    static OPEN = 1;
    readyState = 0;
    sent = [];
    constructor() { sockets.push(this); }
    send(raw) { this.sent.push(JSON.parse(raw)); }
    open() { this.readyState = 1; this.onopen?.(); }
    close() { this.readyState = 3; this.onclose?.(); }
    message(frame) { this.onmessage?.({ data: JSON.stringify(frame) }); }
  }
  const replacements = {
    window: dom.window, document: dom.window.document, navigator: dom.window.navigator,
    localStorage: dom.window.localStorage, WebSocket: Socket,
    HTMLElement: dom.window.HTMLElement, MutationObserver: dom.window.MutationObserver,
    IS_REACT_ACT_ENVIRONMENT: true,
  };
  const previous = Object.entries(replacements).map(([key]) => [key, Object.getOwnPropertyDescriptor(globalThis, key)]);
  for (const [key, value] of Object.entries(replacements)) Object.defineProperty(globalThis, key, { configurable: true, writable: true, value });
  vi.useFakeTimers();
  localStorage.setItem("rdevFileTasks", JSON.stringify([{
    id: "download-ui", dir: "download", device: "device-a", path: "/test.bin",
    name: "test.bin", size: 10, done: 0, status: "running", created: Date.now(),
  }]));
  const root = createRoot(document.getElementById("root"));
  try {
    await act(async () => root.render(createElement(MemoryRouter, { initialEntries: ["/files?device=device-a"] }, createElement(FilesPage))));
    await act(async () => [...document.querySelectorAll("button")].find(button => button.textContent === "files.listView").click());
    const first = sockets[0];
    await act(async () => first.open());
    if (protectedDevice) {
      expect(first.sent.filter(m => m.op === "download_start")).toHaveLength(0);
      expect(first.sent.filter(m => m.op === "auth")).toHaveLength(1);
      await act(async () => first.message({ op: "auth_ok", deviceId: "device-a" }));
    }
    expect(first.sent.filter(m => m.op === "download_start")).toHaveLength(1);
    const firstDownload = first.sent.find(m => m.op === "download_start");
    await act(async () => first.close());
    expect(document.body.textContent).toContain("files.connectionLost");
    const offlinePicker = document.querySelector('input[type="file"]');
    await act(async () => offlinePicker.click());
    Object.defineProperty(offlinePicker, "files", { configurable: true, value: [new NativeFile(["offline"], "offline.txt")] });
    await act(async () => offlinePicker.dispatchEvent(new dom.window.Event("change", { bubbles: true })));
    expect(JSON.parse(localStorage.getItem("rdevFileTasks")).find(task => task.name === "offline.txt"))
      .toMatchObject({ status: "failed", message: "files.connectionLost" });
    await act(async () => vi.advanceTimersByTimeAsync(20000));
    expect(sockets).toHaveLength(2);
    const second = sockets[1];
    await act(async () => second.open());
    if (protectedDevice) {
      const picker = document.querySelector('input[type="file"]');
      await act(async () => picker.click());
      Object.defineProperty(picker, "files", { configurable: true, value: [new NativeFile(["upload"], "upload.txt")] });
      await act(async () => picker.dispatchEvent(new dom.window.Event("change", { bubbles: true })));
      await act(async () => vi.advanceTimersByTimeAsync(6000));
      expect(second.sent.filter(m => m.op === "download_start")).toHaveLength(0);
      expect(second.sent.filter(m => m.op === "upload_start")).toHaveLength(0);
      expect(second.sent.filter(m => m.op === "auth")).toHaveLength(1);
      await act(async () => second.message({ op: "auth_ok", deviceId: "device-a" }));
      await act(async () => vi.advanceTimersByTimeAsync(1));
      expect(second.sent.filter(m => m.op === "upload_start")).toHaveLength(1);
      expect(second.sent.find(m => m.op === "upload_start")).toMatchObject({ deviceId: "device-a", name: "upload.txt" });
    }
    expect(second.sent.filter(m => m.op === "download_start")).toHaveLength(1);
    expect(second.sent.some(m => m.op === "upload_start" && m.name === "offline.txt")).toBe(false);
    const resumedDownload = second.sent.find(m => m.op === "download_start");
    expect(resumedDownload.taskId).not.toBe(firstDownload.taskId);
    await act(async () => second.message({ op: "error", taskId: firstDownload.taskId, message: "old attempt failed" }));
    const persistedTask = () => JSON.parse(localStorage.getItem("rdevFileTasks")).find(task => task.id === "download-ui");
    expect(persistedTask().status).toBe("running");
    await act(async () => second.message({ op: "error", taskId: resumedDownload.taskId, message: "device not connected" }));
    expect(persistedTask()).toMatchObject({ status: "failed", message: "device not connected", id: "download-ui" });
    const listing = second.sent.filter(m => m.op === "list").at(-1);
    await act(async () => first.message({ op: "list_result", requestId: listing.requestId, path: "/stale", entries: [] }));
    expect(document.querySelector('input').value).not.toBe("/stale");
    await act(async () => second.message({ op: "list_result", requestId: listing.requestId, path: "/current", total: 2, truncated: true, entries: [{ name: "first.txt", path: "/current/first.txt", size: 1 }] }));
    expect(document.querySelector('input').value).toBe("/current");
    expect(document.querySelector("table").textContent).not.toContain("files.connectionLost");
    await act(async () => second.message({ op: "error", requestId: listing.requestId, message: "directory unavailable" }));
    expect(document.body.textContent).not.toContain("directory unavailable");
    const loadMore = () => [...document.querySelectorAll("button")].find(b => b.textContent === "files.loadMore");
    await act(async () => loadMore().click());
    if (protectedDevice) await act(async () => second.message({ op: "auth_ok", deviceId: "device-a" }));
    const nextPage = second.sent.filter(m => m.op === "list").at(-1);
    expect(nextPage).toMatchObject({ path: "/current", offset: 1 });
    await act(async () => second.message({ op: "error", requestId: nextPage.requestId, message: "page unavailable" }));
    expect(document.querySelector("table").textContent).toContain("first.txt");
    expect(loadMore()).toBeDefined();
    await act(async () => loadMore().click());
    if (protectedDevice) await act(async () => second.message({ op: "auth_ok", deviceId: "device-a" }));
    const retryPage = second.sent.filter(m => m.op === "list").at(-1);
    expect(retryPage).toMatchObject({ path: "/current", offset: 1 });
    expect(retryPage.requestId).not.toBe(nextPage.requestId);
    const page = { op: "list_result", requestId: retryPage.requestId, path: "/current", offset: 1, total: 2,
      entries: [{ name: "second.txt", path: "/current/second.txt", size: 1 }] };
    await act(async () => second.message(page));
    await act(async () => second.message(page));
    expect(document.querySelector("table").textContent.match(/second\.txt/g)).toHaveLength(1);
    expect(document.querySelector("table").textContent).toContain("first.txt");
    expect(loadMore()).toBeUndefined();

    const pathField = document.querySelector('input[aria-label="files.path"]');
    const beforeIme = second.sent.length;
    for (const flags of [{ isComposing: true }, { keyCode: 229 }]) {
      await act(async () => pathField.dispatchEvent(new dom.window.KeyboardEvent("keydown", { bubbles: true, key: "Enter", ...flags })));
    }
    expect(second.sent).toHaveLength(beforeIme);
    await act(async () => pathField.dispatchEvent(new dom.window.KeyboardEvent("keydown", { bubbles: true, key: "Enter" })));
    if (protectedDevice) await act(async () => second.message({ op: "auth_ok", deviceId: "device-a" }));
    const confirmedPath = second.sent.filter(m => m.op === "list").at(-1);
    expect(confirmedPath.path).toBe("/current");
    expect(confirmedPath.requestId).not.toBe(retryPage.requestId);
    await act(async () => second.message({ op: "list_result", requestId: confirmedPath.requestId, path: "/current", entries: [] }));
    const delayedPicker = document.querySelector('input[type="file"]');
    await act(async () => delayedPicker.click());
    const up = document.querySelector('button[aria-label="files.up"]');
    await act(async () => up.click());
    if (protectedDevice) await act(async () => second.message({ op: "auth_ok", deviceId: "device-a" }));
    const movedList = second.sent.filter(m => m.op === "list").at(-1);
    await act(async () => second.message({ op: "list_result", requestId: movedList.requestId, path: "/elsewhere", entries: [] }));
    await act(async () => fixtures.shell.onDevicePick("device-b"));
    Object.defineProperty(delayedPicker, "files", { configurable: true, value: [new NativeFile(["captured"], "captured.txt")] });
    await act(async () => delayedPicker.dispatchEvent(new dom.window.Event("change", { bubbles: true })));
    if (protectedDevice) await act(async () => second.message({ op: "auth_ok", deviceId: "device-a" }));
    await act(async () => vi.advanceTimersByTimeAsync(1));
    expect(second.sent.find(m => m.op === "upload_start" && m.name === "captured.txt"))
      .toMatchObject({ deviceId: "device-a", parentPath: "/current" });
    await act(async () => fixtures.shell.onDevicePick("device-a"));
    if (protectedDevice) await act(async () => second.message({ op: "auth_ok", deviceId: "device-a" }));
    // A canceled picker cannot later submit files with a stale destination.
    await act(async () => delayedPicker.click());
    await act(async () => delayedPicker.dispatchEvent(new dom.window.Event("cancel")));
    Object.defineProperty(delayedPicker, "files", { configurable: true, value: [new NativeFile(["canceled"], "canceled.txt")] });
    await act(async () => delayedPicker.dispatchEvent(new dom.window.Event("change", { bubbles: true })));
    expect(second.sent.some(m => m.op === "upload_start" && m.name === "canceled.txt")).toBe(false);

    // The actual page exposes a second pane without replacing the first browser.
    const toggle = [...document.querySelectorAll("button")].find(b => b.textContent === "files.showSecondPane");
    await act(async () => toggle.click());
    expect(sockets).toHaveLength(3);
    const targetSocket = sockets[2];
    await act(async () => targetSocket.open());
    await act(async () => fixtures.shell.onDevicePick("device-b"));
    expect(fixtures.shell.selectedDevice).toBe("device-b");
    let targetList = targetSocket.sent.filter(m => m.op === "list").at(-1);
    const blockedItems = [{ name: "not-ready", path: "/not-ready", isDir: true, size: 0 }];
    const assertTransferBlocked = async () => {
      const sent = second.sent.length;
      await act(async () => fixtures.panes.current.get(0).transferItemsTo(1, blockedItems));
      expect(second.sent).toHaveLength(sent);
      expect(targetSocket.sent.some(m => m.op === "mkdir")).toBe(false);
      expect(fixtures.panes.current.get(1).directoryReady()).toBe(false);
    };
    await assertTransferBlocked();
    await act(async () => targetSocket.message({ op: "error", requestId: targetList.requestId, message: "cannot list destination" }));
    await assertTransferBlocked();
    const targetRefresh = [...document.querySelectorAll('button[aria-label="files.refresh"]')].at(-1);
    await act(async () => targetRefresh.click());
    targetList = targetSocket.sent.filter(m => m.op === "list").at(-1);
    await assertTransferBlocked();
    expect(targetList.deviceId).toBe("device-b");
    await act(async () => targetSocket.message({ op: "list_result", requestId: targetList.requestId, path: "/destination", entries: [] }));
    expect(fixtures.panes.current.get(0).deviceId()).toBe("device-a");
    expect(fixtures.panes.current.get(1).deviceId()).toBe("device-b");
    expect(fixtures.panes.current.get(1).directoryReady()).toBe(true);
    let copied;
    await act(async () => {
      copied = fixtures.panes.current.get(0).transferItemsTo(1, [{ name: "empty", path: "/empty", isDir: true, size: 0 }]);
    });
    if (protectedDevice) await act(async () => second.message({ op: "auth_ok", deviceId: "device-a" }));
    const walk = second.sent.filter(m => m.op === "list").at(-1);
    expect(walk.path).toBe("/empty");
    await act(async () => second.message({ op: "list_result", requestId: walk.requestId, path: "/empty", entries: [] }));
    const mkdir = targetSocket.sent.find(m => m.op === "mkdir");
    expect(mkdir).toMatchObject({ deviceId: "device-b", path: "/destination/empty" });
    await act(async () => targetSocket.message({ op: "mkdir_result", requestId: mkdir.requestId, success: true }));
    await copied;
    const refreshedTarget = targetSocket.sent.filter(m => m.op === "list").at(-1);
    await act(async () => targetSocket.message({ op: "list_result", requestId: refreshedTarget.requestId, path: "/destination", entries: [] }));
    await act(async () => toggle.click());
    expect(fixtures.shell.selectedDevice).toBe("device-a");
    expect(document.querySelectorAll("section")[1].hidden).toBe(true);
    expect(targetSocket.readyState).toBe(Socket.OPEN);
    await act(async () => toggle.click());
    expect(sockets).toHaveLength(3);
    expect(document.querySelectorAll("section")[1].hidden).toBe(false);
    expect(fixtures.panes.current.get(1).currentPath()).toBe("/destination");

    await act(async () => second.close());
    await act(async () => fixtures.panes.current.get(0).transferItemsTo(1, [
      { name: "offline-file", path: "/offline-file", isDir: false, size: 4 },
    ]));
    await act(async () => fixtures.panes.current.get(0).transferItemsTo(1, [
      { name: "offline-empty", path: "/offline-empty", isDir: true, size: 0 },
    ]));
    expect(document.body.textContent).toContain("files.connectionLost");
    await act(async () => vi.advanceTimersByTimeAsync(2000));
    const sourceReconnected = sockets.at(-1);
    await act(async () => sourceReconnected.open());
    expect(sourceReconnected.sent.some(m => m.path === "/offline-empty" || m.path === "/offline-file")).toBe(false);
    expect(sourceReconnected.sent.filter(m => m.op === "auth")).toHaveLength(protectedDevice ? 1 : 0);

    const panesRef = { current: new Map() };
    await act(async () => root.render(createElement(MemoryRouter, null, createElement(FilesBrowser, {
      primary: false, leafId: 7, panesRef,
    }))));
    const directorySocket = sockets.at(-1);
    await act(async () => directorySocket.open());
    const createDirectory = panesRef.current.get(7).createDirectory;
    const beginDirectory = async () => {
      let result;
      await act(async () => {
        result = createDirectory("/target/empty", "device-a").then(() => "created", error => error.message);
      });
      if (protectedDevice) {
        await act(async () => directorySocket.message({ op: "auth_ok", deviceId: "device-a" }));
      }
      const request = directorySocket.sent.filter(m => m.op === "mkdir").at(-1);
      expect(request).toMatchObject({ deviceId: "device-a", path: "/target/empty" });
      return { result, request };
    };
    let operation = await beginDirectory();
    await act(async () => directorySocket.message({ op: "mkdir_result", requestId: operation.request.requestId, success: true }));
    expect(await operation.result).toBe("created");
    operation = await beginDirectory();
    await act(async () => directorySocket.message({ op: "mkdir_result", requestId: operation.request.requestId, success: false, error: "file exists" }));
    expect(await operation.result).toBe("file exists");
    operation = await beginDirectory();
    await act(async () => directorySocket.message({ op: "error", requestId: operation.request.requestId, message: "device unavailable" }));
    expect(await operation.result).toBe("device unavailable");
    operation = await beginDirectory();
    await act(async () => vi.advanceTimersByTimeAsync(30000));
    expect(await operation.result).toBe("files.directoryTimeout");
    operation = await beginDirectory();
    await act(async () => directorySocket.close());
    expect(await operation.result).toBe("files.connectionLost");
    await act(async () => {
      await expect(createDirectory("/offline-directory", "device-a")).rejects.toThrow("files.connectionLost");
    });
    await act(async () => vi.advanceTimersByTimeAsync(2000));
    const directoryReconnected = sockets.at(-1);
    await act(async () => directoryReconnected.open());
    expect(directoryReconnected.sent.some(m => m.op === "mkdir" || m.op === "auth")).toBe(false);


  } finally {
    await act(async () => root.unmount());
    vi.useRealTimers();
    dom.window.close();
    for (const [key, descriptor] of previous) {
      if (descriptor) Object.defineProperty(globalThis, key, descriptor);
      else delete globalThis[key];
    }
  }
});


it("batches concurrent file progress, flushes on page exit, and leaves idle panes quiet", async () => {
  fixtures.devices.forEach(device => { device.hasPassword = false; });
  const originalSocket = globalThis.WebSocket;
  const sockets = [];
  class Socket {
    static OPEN = 1;
    readyState = 0;
    sent = [];
    constructor() { sockets.push(this); }
    send(raw) { this.sent.push(JSON.parse(raw)); }
    close() { this.readyState = 3; }
    open() { this.readyState = 1; this.onopen?.(); }
    message(frame) { this.onmessage?.({ data: JSON.stringify(frame) }); }
    chunk(id, offset) { this.onmessage?.({ data: encodeFrame(0x22, id, offset, new Uint8Array([offset % 256]).buffer) }); }
  }
  globalThis.WebSocket = Socket;
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  vi.useFakeTimers();
  localStorage.setItem("rdevFileTasks", JSON.stringify(["a", "b"].map(id => ({
    id, dir: "download", device: `device-${id}`, path: `/${id}.bin`,
    name: `${id}.bin`, size: 1000, done: 0, status: "running", created: Date.now(),
  }))));
  const writes = vi.spyOn(Storage.prototype, "setItem");
  const commits = vi.fn();
  const panesRef = { current: new Map() };
  const host = document.createElement("div");
  document.body.append(host);
  const root = createRoot(host);
  const saved = () => JSON.parse(localStorage.getItem("rdevFileTasks"));
  try {
    await act(async () => root.render(createElement(MemoryRouter, null,
      createElement(Profiler, { id: "files", onRender: commits }, createElement(FilesBrowser, {
        primary: true, leafId: 0, panesRef,
      })))));
    const socket = sockets[0];
    await act(async () => socket.open());
    const downloads = socket.sent.filter(message => message.op === "download_start");
    expect(downloads).toHaveLength(2);
    const sourceSHA = createHash("sha256").update(Uint8Array.from({length:1000}, (_, offset) => offset % 256)).digest("hex");
    await act(async () => downloads.forEach(task => socket.message({op:"download_start",taskId:task.taskId,size:1000,sha256:sourceSHA})));
    writes.mockClear();
    commits.mockClear();
    for (let offset = 0; offset < 100; offset++) {
      await act(async () => downloads.forEach(task => socket.chunk(task.taskId, offset)));
    }
    expect(writes).not.toHaveBeenCalled();
    expect(commits).not.toHaveBeenCalled();
    await act(async () => vi.advanceTimersByTimeAsync(500));
    expect(writes).toHaveBeenCalledTimes(1);
    expect(saved().map(task => task.done)).toEqual([100, 100]);
    await act(async () => socket.chunk(downloads[0].taskId, 100));
    window.dispatchEvent(new Event("pagehide"));
    expect(saved().map(task => task.done)).toEqual([101, 100]);
    await act(async () => downloads.forEach(task => socket.message({ op: "transfer_error", taskId: task.taskId, message: "fixture failure" })));
    expect(saved().every(task => task.status === "failed")).toBe(true);
    commits.mockClear();
    writes.mockClear();
    await act(async () => vi.advanceTimersByTimeAsync(5000));
    expect(commits).not.toHaveBeenCalled();
    expect(writes).not.toHaveBeenCalled();

    await act(async () => panesRef.current.get(0).receiveUpload(new NativeFile(["fixture"], "queued.txt"), "/target", "device-a"));
    await act(async () => vi.advanceTimersByTimeAsync(1));
    const upload = socket.sent.find(message => message.op === "upload_start");
    expect(upload).toBeDefined();
    const card = [...host.querySelectorAll("strong")].find(element => element.textContent === "queued.txt").parentElement.parentElement.parentElement;
    expect(card.querySelectorAll("button")).toHaveLength(1);
    const cancel = card.querySelector('button[aria-label="files.cancel queued.txt"]');
    expect(cancel).not.toBeNull();
    await act(async () => cancel.click());
    expect(socket.sent.at(-1)).toMatchObject({ op: "cancel", taskId: upload.taskId });
    await act(async () => socket.message({ op: "upload_ready", taskId: upload.taskId, path: "/target/queued.txt", offset: 0 }));
    expect(saved().find(task => task.name === "queued.txt").status).toBe("canceled");
    expect(card.querySelectorAll("button")).toHaveLength(1);
    expect(card.querySelector("button").textContent).toBe("files.clear");
    await act(async () => card.querySelector("button").click());
    expect(saved().some(task => task.name === "queued.txt")).toBe(false);
  } finally {
    await act(async () => root.unmount());
    host.remove();
    writes.mockRestore();
    localStorage.clear();
    vi.useRealTimers();
    globalThis.WebSocket = originalSocket;
    delete globalThis.IS_REACT_ACT_ENVIRONMENT;
  }
});
