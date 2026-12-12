// @vitest-environment jsdom
import { act, createElement } from "react";
import { createRoot } from "react-dom/client";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import { desktopKeyboardRelease, useDesktopReconnect, useDesktopVideoResources } from "../ui/lib/desktop-session";
import { loadDesktopSettings, persistDesktopSettings } from "../ui/lib/desktop-model";

let root;
beforeEach(() => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  root = createRoot(document.createElement("div"));
});
afterEach(async () => {
  await act(async () => root.unmount());
  vi.useRealTimers();
  vi.unstubAllGlobals();
  localStorage.clear();
  delete globalThis.IS_REACT_ACT_ENVIRONMENT;
});

it("ignores reconnects after a device, mode, generation, manual stop or visibility change", async () => {
  vi.useFakeTimers();
  let reconnect;
  const initial = { manual: false, sequence: 1, mode: "desktop", device: "dev", visible: true };
  const refs = Object.fromEntries(Object.entries(initial).map(([key, current]) => [key, { current }]));
  function Session() { reconnect = useDesktopReconnect(refs); return null; }
  await act(async () => root.render(createElement(Session)));
  const connect = vi.fn();
  for (const [key, next] of Object.entries({ manual: true, sequence: 2, mode: "gpu", device: "b", visible: false })) {
    reconnect.schedule("dev", 1, connect);
    refs[key].current = next;
    await vi.runAllTimersAsync();
    refs[key].current = initial[key];
  }
  expect(connect).not.toHaveBeenCalled();
  reconnect.schedule("dev", 1, connect);
  reconnect.schedule("dev", 1, connect);
  await vi.runAllTimersAsync();
  expect(connect).toHaveBeenCalledExactlyOnceWith("desktop");
});

it("clears held keys even if a departing GPU socket rejects the release", () => {
  const held = { current: new Map([["a", { code: "KeyA" }]]) };
  const onError = vi.fn();
  const { gpuReleaseKeyboard } = desktopKeyboardRelease({
    socket: { current: { readyState: WebSocket.OPEN } },
    held, mode: { current: "gpu" }, input: {},
    sendGPU: () => { throw new Error("closed"); }, onError,
  });
  gpuReleaseKeyboard();
  expect(held.current.size).toBe(0);
  expect(onError).toHaveBeenCalledOnce();
});

it("closes a decoder and revokes the video URL even after React removed the element", async () => {
  const revokeObjectURL = vi.fn();
  vi.stubGlobal("URL", { createObjectURL: () => "blob:movie", revokeObjectURL });
  const video = { current: document.createElement("video") };
  let media;
  function Session() { media = useDesktopVideoResources(video); return null; }
  await act(async () => root.render(createElement(Session)));
  const close = vi.fn();
  const detach = vi.fn();
  media.gpuVideoDecoderRef.current = { close };
  media.gpuMediaCleanupRef.current = detach;
  media.attachMedia({});
  video.current = null;
  media.disposeVideo();
  media.disposeVideo();
  expect(detach).toHaveBeenCalledOnce();
  expect(close).toHaveBeenCalledOnce();
  expect(revokeObjectURL).toHaveBeenCalledExactlyOnceWith("blob:movie");
});

it("round trips common desktop preferences without affecting the other pane", () => {
  const prefs = loadDesktopSettings("page.", "gpu.");
  persistDesktopSettings("panel.", { ...prefs, control: true, clipboardMode: "remote-to-local", inputBackend: "native" });
  expect(loadDesktopSettings("panel.", "gpu.")).toMatchObject({ control: true, clipboardMode: "remote-to-local", inputBackend: "native" });
  expect(loadDesktopSettings("page.", "gpu.")).toEqual(prefs);
});
