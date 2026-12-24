export type ClientPlatformOS = "windows" | "macos" | "linux" | "android";
export type ClientPlatformArch = "amd64" | "arm64" | "win7" | "universal";
export type ClientDownloadFlavor = "go" | "rs" | "nx" | "android";

export interface ClientDownloadItem {
  id: string;
  os: ClientPlatformOS;
  arch: ClientPlatformArch;
  flavor: ClientDownloadFlavor;
  label: string;
  asset: string;
  proxyUrl: string;
  directUrl: string;
  gui: boolean;
  note?: string;
}

export interface DetectedPlatform {
  os: ClientPlatformOS;
  arch: ClientPlatformArch;
}

export interface RDevSchemeParams {
  server: string;
  id?: string;
  name?: string;
  password?: string;
  auto?: boolean;
}

export function buildRDevSchemeURL(params: RDevSchemeParams): string {
  const server = params.server.trim();
  if (!server) return "rdev://open";
  const q = new URLSearchParams();
  q.set("server", server);
  if (params.id?.trim()) q.set("id", params.id.trim());
  if (params.name?.trim()) q.set("name", params.name.trim());
  if (params.password) q.set("password", params.password);
  if (params.auto !== false) q.set("auto", "1");
  return `rdev://connect?${q.toString()}`;
}

export function detectVisitorPlatform(
  ua = typeof navigator !== "undefined" ? navigator.userAgent : "",
  platformHint = typeof navigator !== "undefined" ? navigator.platform : "",
  archHint = "",
): DetectedPlatform {
  const s = `${ua} ${platformHint}`.toLowerCase();
  const a = `${archHint} ${ua}`.toLowerCase();

  if (s.includes("android")) {
    return { os: "android", arch: "universal" };
  }
  const isArm =
    a.includes("arm64") ||
    a.includes("aarch64") ||
    a.includes("arm") ||
    (s.includes("mac") && !a.includes("intel") && !a.includes("x86"));

  if (s.includes("win")) {
    return { os: "windows", arch: isArm ? "arm64" : "amd64" };
  }
  if (s.includes("mac") || s.includes("darwin")) {
    return { os: "macos", arch: isArm ? "arm64" : "amd64" };
  }
  return { os: "linux", arch: isArm ? "arm64" : "amd64" };
}

export function fallbackDownloadItems(): ClientDownloadItem[] {
  const mk = (
    id: string,
    os: ClientPlatformOS,
    arch: ClientPlatformArch,
    flavor: ClientDownloadFlavor,
    label: string,
    asset: string,
    gui: boolean,
  ): ClientDownloadItem => {
    const q = encodeURIComponent(asset);
    return {
      id,
      os,
      arch,
      flavor,
      label,
      asset,
      proxyUrl: `/download-release-proxy?asset=${q}&tag=latest`,
      directUrl: `/download-release?asset=${q}&tag=latest`,
      gui,
    };
  };
  return [
    mk("win-amd64-rs", "windows", "amd64", "rs", "Windows (x64 · Rust CPUI)", "rdev-client-rs-windows-amd64.zip", true),
    mk("win-arm64-rs", "windows", "arm64", "rs", "Windows (ARM64 · Rust CPUI)", "rdev-client-rs-windows-arm64.zip", true),
    mk("win-amd64-go", "windows", "amd64", "go", "Windows (x64 · Go mygo)", "rdev-client-windows-amd64.exe", true),
    mk("win-arm64-go", "windows", "arm64", "go", "Windows (ARM64 · Go mygo)", "rdev-client-windows-arm64.exe", true),
    mk("mac-arm64-rs", "macos", "arm64", "rs", "macOS (Apple Silicon · Rust CPUI)", "rdev-client-rs-darwin-arm64.tar.gz", true),
    mk("mac-amd64-rs", "macos", "amd64", "rs", "macOS (Intel · Rust CPUI)", "rdev-client-rs-darwin-amd64.tar.gz", true),
    mk("mac-arm64-go", "macos", "arm64", "go", "macOS (Apple Silicon · Go mygo)", "rdev-client-darwin-arm64", true),
    mk("mac-amd64-go", "macos", "amd64", "go", "macOS (Intel · Go mygo)", "rdev-client-darwin-amd64", true),
    mk("linux-amd64-rs", "linux", "amd64", "rs", "Linux (x64 · Rust CPUI)", "rdev-client-rs-linux-amd64.tar.gz", true),
    mk("linux-arm64-rs", "linux", "arm64", "rs", "Linux (ARM64 · Rust CPUI)", "rdev-client-rs-linux-arm64.tar.gz", true),
    mk("linux-amd64-go", "linux", "amd64", "go", "Linux (x64 · Go mygo)", "rdev-client-linux-amd64", true),
    mk("linux-arm64-go", "linux", "arm64", "go", "Linux (ARM64 · Go mygo)", "rdev-client-linux-arm64", true),
    mk("linux-amd64-nx", "linux", "amd64", "nx", "Linux (x64 · NX native CLI)", "rdev-native-linux-amd64", false),
    mk("win-amd64-nx", "windows", "amd64", "nx", "Windows (x64 · NX native CLI)", "rdev-native-windows-amd64.exe", false),
    mk("mac-arm64-nx", "macos", "arm64", "nx", "macOS (Apple Silicon · NX native CLI)", "rdev-native-darwin-arm64", false),
    mk("android-apk", "android", "universal", "android", "Android APK", "rdev-android-apk-debug.apk", true),
  ];
}

export function pickRecommendedDownload(
  items: ClientDownloadItem[],
  platform: DetectedPlatform,
  flavor: "go" | "rs" | "nx",
): ClientDownloadItem | undefined {
  if (platform.os === "android") {
    return items.find((i) => i.os === "android");
  }
  const exact = items.find((i) => i.os === platform.os && i.arch === platform.arch && i.flavor === flavor);
  const sameFlavor = items.find((i) => i.os === platform.os && i.flavor === flavor);
  if (flavor === "nx") return exact ?? sameFlavor;
  return exact ?? sameFlavor ?? items.find((i) => i.os === platform.os) ?? items[0];
}
