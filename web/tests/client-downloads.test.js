import { describe, expect, test } from "bun:test";
import {
  buildRDevSchemeURL,
  detectVisitorPlatform,
  fallbackDownloadItems,
  pickRecommendedDownload,
} from "../ui/lib/client-downloads";

describe("client-downloads", () => {
  test("buildRDevSchemeURL encodes server and optional params", () => {
    const url = buildRDevSchemeURL({
      server: "tcp://1.2.3.4:8081,wss://rdev.example.com",
      id: "workstation",
      password: "sec ret",
      auto: true,
    });
    expect(url.startsWith("rdev://connect?")).toBe(true);
    const parsed = new URL(url);
    expect(parsed.searchParams.get("server")).toBe(
      "tcp://1.2.3.4:8081,wss://rdev.example.com",
    );
    expect(parsed.searchParams.get("id")).toBe("workstation");
    expect(parsed.searchParams.get("password")).toBe("sec ret");
    expect(parsed.searchParams.get("auto")).toBe("1");
  });

  test("detectVisitorPlatform and pickRecommendedDownload match OS and flavor", () => {
    const items = fallbackDownloadItems();
    const win = detectVisitorPlatform("Mozilla/5.0 (Windows NT 10.0; Win64; x64)", "Win32");
    expect(win).toEqual({ os: "windows", arch: "amd64" });
    expect(pickRecommendedDownload(items, win, "rs")?.asset).toBe(
      "rdev-client-rs-windows-amd64.zip",
    );
    expect(pickRecommendedDownload(items, win, "go")?.asset).toBe(
      "rdev-client-windows-amd64.exe",
    );

    const linuxArm = detectVisitorPlatform("Mozilla/5.0 (X11; Linux aarch64)", "Linux aarch64");
    expect(linuxArm).toEqual({ os: "linux", arch: "arm64" });
    expect(pickRecommendedDownload(items, linuxArm, "go")?.asset).toBe(
      "rdev-client-linux-arm64",
    );
  });
});
