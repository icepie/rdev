// @vitest-environment jsdom
import { act, createElement, createRef } from "react";
import { createRoot } from "react-dom/client";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import {
  clampZoomState,
  hostPlatformFromOS,
  mouseGain,
  wheelAccel,
  zoomAroundPoint,
} from "../ui/lib/desktop-touch";
import { DesktopTouchControls } from "../ui/components/desktop-touch-controls";

let host;
let stage;
let root;

const makeAdapter = () => ({
  movePointer: vi.fn(),
  buttonDown: vi.fn(),
  buttonUp: vi.fn(),
  wheel: vi.fn(),
  keyDown: vi.fn(),
  keyUp: vi.fn(),
  sendText: vi.fn(),
  getContentRect: () => new DOMRect(0, 0, 400, 300),
});

beforeEach(() => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true;
  host = document.createElement("div");
  stage = document.createElement("div");
  stage.getBoundingClientRect = () => new DOMRect(0, 0, 400, 300);
  host.append(stage);
  document.body.append(host);
  root = createRoot(stage);
});

afterEach(async () => {
  await act(async () => root.unmount());
  host.remove();
  delete globalThis.IS_REACT_ACT_ENVIRONMENT;
});

it("computes TailRemote velocity gain, wheel acceleration, and bounded pinch zoom", () => {
  expect(mouseGain(400, 0.05)).toBeCloseTo(1, 3);
  expect(mouseGain(400, 2.0)).toBeGreaterThan(mouseGain(400, 0.1));
  expect(wheelAccel(0.1)).toBeCloseTo(1, 3);
  expect(wheelAccel(2.0)).toBeCloseTo(2.4, 3);

  expect(clampZoomState({ scale: 0.5, tx: -50, ty: -50 }, 400, 300)).toEqual({
    scale: 1,
    tx: 0,
    ty: 0,
  });
  const zoomed = zoomAroundPoint({ scale: 1, tx: 0, ty: 0 }, 2, 200, 150, 0, 0, 400, 300);
  expect(zoomed).toEqual({ scale: 2, tx: -200, ty: -150 });
  expect(hostPlatformFromOS("darwin")).toBe("macos");
  expect(hostPlatformFromOS("windows")).toBe("windows");
  expect(hostPlatformFromOS("linux")).toBe("linux");
});

it("renders TailRemote mouse dock, solo keyboard in direct mode, and dispatches dock button & keybar events", async () => {
  const adapter = makeAdapter();
  const stageRef = { current: stage };
  const adapterRef = { current: adapter };
  const onZoomChange = vi.fn();

  await act(async () =>
    root.render(
      createElement(DesktopTouchControls, {
        active: true,
        mode: "mouse",
        stageRef,
        adapterRef,
        hostPlatform: "macos",
        zoom: { scale: 2, tx: -50, ty: -50 },
        onZoomChange,
        t: (k) => k,
      }),
    ),
  );

  const dock = stage.querySelector('[role="group"][aria-label="desktop.touchMouseControls"]');
  expect(dock).toBeTruthy();
  expect(dock.classList.contains("dock-hidden")).toBe(false);

  // Reset zoom pill resets to 1x
  const resetZoom = stage.querySelector('button[aria-label="desktop.touchResetZoom"]');
  expect(resetZoom).toBeTruthy();
  await act(async () => resetZoom.click());
  expect(onZoomChange).toHaveBeenCalledWith({ scale: 1, tx: 0, ty: 0 });

  // Left mouse dock button press/release
  const leftBtn = stage.querySelector('button[data-mouse-btn="0"]');
  await act(async () => {
    leftBtn.dispatchEvent(new PointerEvent("pointerdown", { bubbles: true, pointerId: 1, clientX: 50, clientY: 260 }));
    leftBtn.dispatchEvent(new PointerEvent("pointerup", { bubbles: true, pointerId: 1, clientX: 50, clientY: 260 }));
  });
  expect(adapter.buttonDown).toHaveBeenCalledWith(0, 0.5, 0.5, { ctrl: false, alt: false, shift: false, meta: false });
  expect(adapter.buttonUp).toHaveBeenCalledWith(0, 0.5, 0.5, { ctrl: false, alt: false, shift: false, meta: false });

  // Opening soft keyboard reveals TailRemote 2-row special keybar with macOS symbols
  const kbBtn = stage.querySelector('button[aria-label="desktop.touchKeyboard"]');
  await act(async () => kbBtn.click());
  const keyBar = stage.querySelector('[role="toolbar"][aria-label="desktop.touchSpecialKeys"]');
  expect(keyBar).toBeTruthy();
  expect(keyBar.textContent).toContain("⌘C");
  expect(keyBar.textContent).toContain("Esc");

  // Latch ⌘ then tap Esc -> releases ⌘ after Esc
  const cmdBtn = [...keyBar.querySelectorAll("button")].find((b) => b.textContent === "⌘");
  const escBtn = [...keyBar.querySelectorAll("button")].find((b) => b.textContent === "Esc");
  await act(async () => cmdBtn.click());
  expect(adapter.keyDown).toHaveBeenCalledWith("MetaLeft", "Meta", expect.objectContaining({ meta: true }));
  await act(async () => escBtn.click());
  expect(adapter.keyDown).toHaveBeenCalledWith("Escape", "Escape", expect.objectContaining({ meta: true }));
  expect(adapter.keyUp).toHaveBeenCalledWith("MetaLeft", "Meta", { ctrl: false, alt: false, shift: false, meta: false });

  // Hide keyboard and switch to direct mode -> dock hidden, keyboard solo
  const hideBtn = keyBar.querySelector('button[aria-label="desktop.touchHideKeyboard"]');
  await act(async () => hideBtn.click());
  await act(async () =>
    root.render(
      createElement(DesktopTouchControls, {
        active: true,
        mode: "direct",
        stageRef,
        adapterRef,
        hostPlatform: "windows",
        zoom: { scale: 1, tx: 0, ty: 0 },
        onZoomChange,
        t: (k) => k,
      }),
    ),
  );
  expect(stage.querySelector('[role="group"][aria-label="desktop.touchMouseControls"]').classList.contains("dock-hidden")).toBe(true);
  expect(stage.querySelector('button[aria-label="desktop.touchKeyboard"]').classList.contains("dock-solo")).toBe(true);
});
