import { describe, expect, it } from "vitest";
import { OS_ICONS, resolveOsIconKey } from "../ui/components/os-icon-paths";

describe("resolveOsIconKey", () => {
  it("resolves NAS, hypervisor, SBC, and domestic Linux distros via osId and osName", () => {
    const cases = [
      [["linux", "fnOS v0.8.45", "fnos"], "fnos"],
      [["linux", "飞牛私有云 fnOS", ""], "fnos"],
      [["linux", "Synology DSM 7.2.1", "synology"], "synology"],
      [["linux", "Unraid 6.12.10", "unraid"], "unraid"],
      [["linux", "Proxmox VE", "proxmox"], "proxmox"],
      [["linux", "TrueNAS-SCALE-24.04.2", "truenas"], "truenas"],
      [["linux", "QNAP QTS 5.1.8", "qnap"], "qnap"],
      [["linux", "ZimaOS 1.2.4", "zimaos"], "zimaos"],
      [["linux", "CasaOS", "casaos"], "zimaos"],
      [["linux", "OpenWrt 23.05.5", "openwrt"], "openwrt"],
      [["linux", "ImmortalWrt 23.05", "immortalwrt"], "openwrt"],
      [["linux", "Armbian 24.8.1 bookworm", "armbian"], "armbian"],
      [["linux", "Raspbian GNU/Linux 12 (bookworm)", "raspbian"], "raspbian"],
      [["linux", "Deepin 23", "deepin"], "deepin"],
      [["linux", "UnionTech OS Server 20", "uos"], "deepin"],
      [["linux", "openEuler 24.03 LTS", "openeuler"], "openeuler"],
      [["linux", "Anolis OS 23", "anolis"], "anolis"],
      [["linux", "Alibaba Cloud Linux 3", "alinux"], "anolis"],
      [["linux", "Kylin Linux Advanced Server V10", "kylin"], "kylin"],
      [["linux", "TencentOS Server 3.1", "tencentos"], "tencentos"],
    ];
    for (const [[os, osName, osId], want] of cases) {
      expect(resolveOsIconKey(os, osName, osId)).toBe(want);
      expect(OS_ICONS[want]?.d).toBeTruthy();
    }
  });

  it("resolves mainstream, enterprise, and rolling Linux distros from legacy osName alone", () => {
    const cases = [
      ["Ubuntu 24.04.1 LTS", "ubuntu"],
      ["Debian GNU/Linux 12 (bookworm)", "debian"],
      ["Arch Linux", "arch"],
      ["Manjaro Linux", "manjaro"],
      ["EndeavourOS Linux", "endeavouros"],
      ["CachyOS Linux", "cachyos"],
      ["Garuda Linux", "garuda"],
      ["Fedora Linux 41 (Workstation Edition)", "fedora"],
      ["CentOS Stream 9", "centos"],
      ["Red Hat Enterprise Linux 9.4", "rhel"],
      ["Rocky Linux 9.4 (Blue Onyx)", "rocky"],
      ["AlmaLinux 9.4 (Seafoam Ocelot)", "almalinux"],
      ["Oracle Linux Server 9.4", "oracle"],
      ["Amazon Linux 2023", "amazon"],
      ["Alpine Linux v3.20", "alpine"],
      ["openSUSE Tumbleweed", "opensuse"],
      ["NixOS 24.11 (Vicuña)", "nixos"],
      ["Kali GNU/Linux Rolling", "kali"],
      ["Linux Mint 22", "mint"],
      ["Pop!_OS 22.04 LTS", "popos"],
      ["Gentoo Linux", "gentoo"],
      ["Void Linux", "void"],
      ["elementary OS 7.1 Horus", "elementary"],
      ["Zorin OS 17.1", "zorin"],
      ["Slackware 15.0", "slackware"],
      ["FreeBSD 14.1-RELEASE", "freebsd"],
    ];
    for (const [osName, want] of cases) {
      expect(resolveOsIconKey("linux", osName)).toBe(want);
      expect(OS_ICONS[want]?.d).toBeTruthy();
    }
  });

  it("prioritizes specific derivatives over upstream Debian/Arch and falls back to Tux", () => {
    expect(resolveOsIconKey("linux", "Pop!_OS 22.04 (Debian/Ubuntu)")).toBe("popos");
    expect(resolveOsIconKey("linux", "Kali GNU/Linux (Debian)")).toBe("kali");
    expect(resolveOsIconKey("linux", "Armbian Debian 12")).toBe("armbian");
    expect(resolveOsIconKey("linux", "Custom Embedded Linux")).toBe("linux");
    expect(resolveOsIconKey("linux")).toBe("linux");
    expect(resolveOsIconKey("darwin", "macOS 15.2")).toBe("macos");
    expect(resolveOsIconKey("windows", "Windows 11 Pro")).toBe("windows");
    expect(resolveOsIconKey("android", "Android 14")).toBe("android");
    expect(resolveOsIconKey(undefined)).toBeNull();
  });
});
