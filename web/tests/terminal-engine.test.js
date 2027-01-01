import { describe, expect, it } from "vitest";
import {
  normalizeRendererMode,
  resolveInitialEngine,
} from "../ui/lib/xterm-terminal";
import {
  applyMobileTerminalModifiers,
  detectTouchKeyboardDefault,
} from "../ui/components/terminal-mobile-bar";

describe("terminal dual-engine selection", () => {
  const webgpuCapable = {
    hasWasm: true,
    hasWebGPU: true,
    hasWebGL2: true,
    hasHardwareWebGL2: true,
    resttySupported: true,
    gpuRendererLabel: "ANGLE (Apple, Apple M4, Metal)",
  };

  const hardwareWebglOnly = {
    hasWasm: true,
    hasWebGPU: false,
    hasWebGL2: true,
    hasHardwareWebGL2: true,
    resttySupported: true,
    gpuRendererLabel: "Adreno (TM) 740",
  };

  const softwareGpu = {
    hasWasm: true,
    hasWebGPU: false,
    hasWebGL2: true,
    hasHardwareWebGL2: false,
    resttySupported: false,
    gpuRendererLabel: "Google SwiftShader",
  };

  const noGpuBrowser = {
    hasWasm: true,
    hasWebGPU: false,
    hasWebGL2: false,
    hasHardwareWebGL2: false,
    resttySupported: false,
    gpuRendererLabel: "",
  };

  const noWasmBrowser = {
    hasWasm: false,
    hasWebGPU: true,
    hasWebGL2: true,
    hasHardwareWebGL2: true,
    resttySupported: false,
    gpuRendererLabel: "NVIDIA GeForce RTX 4090",
  };

  it("normalizes stored renderer preference modes", () => {
    expect(normalizeRendererMode(null)).toBe("auto");
    expect(normalizeRendererMode("restty")).toBe("restty");
    expect(normalizeRendererMode("webgl")).toBe("xterm-webgl");
    expect(normalizeRendererMode("xterm-webgl")).toBe("xterm-webgl");
    expect(normalizeRendererMode("dom")).toBe("xterm-dom");
    expect(normalizeRendererMode("xterm-dom")).toBe("xterm-dom");
    expect(normalizeRendererMode("unknown")).toBe("auto");
  });

  it("selects GPU Restty on any WASM+GPU capable browser and falls back based on capabilities, not OS/UA", () => {
    expect(resolveInitialEngine("auto", webgpuCapable)).toBe("restty");
    expect(resolveInitialEngine("auto", hardwareWebglOnly)).toBe("restty");
    expect(resolveInitialEngine("auto", softwareGpu)).toBe("xterm-dom");
    expect(resolveInitialEngine("auto", noGpuBrowser)).toBe("xterm-dom");
    expect(resolveInitialEngine("auto", noWasmBrowser)).toBe("xterm-webgl");
  });

  it("honors explicit user renderer overrides with safe fallbacks", () => {
    expect(resolveInitialEngine("restty", hardwareWebglOnly)).toBe("restty");
    expect(resolveInitialEngine("xterm-webgl", hardwareWebglOnly)).toBe("xterm-webgl");
    expect(resolveInitialEngine("xterm-dom", webgpuCapable)).toBe("xterm-dom");
    expect(resolveInitialEngine("restty", noGpuBrowser)).toBe("xterm-dom");
    expect(resolveInitialEngine("restty", noWasmBrowser)).toBe("xterm-dom");
    expect(resolveInitialEngine("xterm-webgl", noGpuBrowser)).toBe("xterm-dom");
  });
});

describe("mobile sticky terminal modifiers", () => {
  it("passes through unchanged when no modifier is armed", () => {
    expect(applyMobileTerminalModifiers("ls", { ctrl: false, alt: false })).toEqual({
      out: "ls",
      consumed: false,
    });
  });

  it("transforms letters and symbols when Ctrl is armed", () => {
    expect(applyMobileTerminalModifiers("c", { ctrl: true, alt: false })).toEqual({
      out: "\x03",
      consumed: true,
    });
    expect(applyMobileTerminalModifiers("L", { ctrl: true, alt: false })).toEqual({
      out: "\x0c",
      consumed: true,
    });
    expect(applyMobileTerminalModifiers("[", { ctrl: true, alt: false })).toEqual({
      out: "\x1b",
      consumed: true,
    });
  });

  it("prefixes ESC when Alt is armed and combines Alt+Ctrl", () => {
    expect(applyMobileTerminalModifiers("b", { ctrl: false, alt: true })).toEqual({
      out: "\x1bb",
      consumed: true,
    });
    expect(applyMobileTerminalModifiers("x", { ctrl: true, alt: true })).toEqual({
      out: "\x1b\x18",
      consumed: true,
    });
  });

  it("shows the accessory keyboard bar by default on phones AND tablets (portrait & landscape)", () => {
    // Tablet in landscape (1180x820, coarse primary pointer)
    expect(
      detectTouchKeyboardDefault({
        coarsePointer: true,
        anyCoarsePointer: true,
        maxTouchPoints: 5,
        innerWidth: 1180,
        narrowViewport: false,
      }),
    ).toBe(true);
    // Tablet in landscape with Bluetooth mouse/stylus attached (fine primary, coarse secondary)
    expect(
      detectTouchKeyboardDefault({
        coarsePointer: false,
        anyCoarsePointer: true,
        maxTouchPoints: 5,
        innerWidth: 1280,
        narrowViewport: false,
      }),
    ).toBe(true);
    // Narrow mobile viewport
    expect(
      detectTouchKeyboardDefault({
        coarsePointer: false,
        anyCoarsePointer: false,
        maxTouchPoints: 0,
        innerWidth: 390,
        narrowViewport: true,
      }),
    ).toBe(true);
    // Desktop mouse-only screen
    expect(
      detectTouchKeyboardDefault({
        coarsePointer: false,
        anyCoarsePointer: false,
        maxTouchPoints: 0,
        innerWidth: 1440,
        narrowViewport: false,
      }),
    ).toBe(false);
  });
});
