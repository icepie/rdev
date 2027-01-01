import { describe, expect, it } from "vitest";
import {
  normalizeRendererMode,
  resolveInitialEngine,
} from "../ui/lib/xterm-terminal";
import { applyMobileTerminalModifiers } from "../ui/components/terminal-mobile-bar";

describe("terminal dual-engine selection", () => {
  const desktopGpu = {
    isMobile: false,
    isWebView: false,
    hasWebGPU: true,
    hasWebGL2: true,
    hasHardwareWebGL2: true,
    resttyRecommended: true,
    gpuRendererLabel: "ANGLE (Apple, Apple M4, Metal)",
  };

  const desktopWebglOnly = {
    isMobile: false,
    isWebView: false,
    hasWebGPU: false,
    hasWebGL2: true,
    hasHardwareWebGL2: true,
    resttyRecommended: true,
    gpuRendererLabel: "NVIDIA GeForce RTX 4090",
  };

  const desktopSoftware = {
    isMobile: false,
    isWebView: false,
    hasWebGPU: false,
    hasWebGL2: true,
    hasHardwareWebGL2: false,
    resttyRecommended: false,
    gpuRendererLabel: "Google SwiftShader",
  };

  const androidMobile = {
    isMobile: true,
    isWebView: false,
    hasWebGPU: true,
    hasWebGL2: true,
    hasHardwareWebGL2: true,
    resttyRecommended: false,
    gpuRendererLabel: "Adreno (TM) 740",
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

  it("selects GPU Restty on compatible desktop and DOM on Android/software GPU in auto mode", () => {
    expect(resolveInitialEngine("auto", desktopGpu)).toBe("restty");
    expect(resolveInitialEngine("auto", desktopWebglOnly)).toBe("restty");
    expect(resolveInitialEngine("auto", desktopSoftware)).toBe("xterm-dom");
    expect(resolveInitialEngine("auto", androidMobile)).toBe("xterm-dom");
  });

  it("honors explicit user renderer overrides with safe fallbacks", () => {
    expect(resolveInitialEngine("restty", androidMobile)).toBe("restty");
    expect(resolveInitialEngine("xterm-webgl", androidMobile)).toBe("xterm-webgl");
    expect(resolveInitialEngine("xterm-dom", desktopGpu)).toBe("xterm-dom");
    expect(
      resolveInitialEngine("restty", {
        ...desktopSoftware,
        hasWebGPU: false,
        hasWebGL2: false,
      }),
    ).toBe("xterm-dom");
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
});
