<div align="center">

<br />

<img src="../assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote

**最快的远程桌面。0.5 MB 原生被控端（macOS · Windows · Linux），支持 Tailscale 与局域网直连。**

**[原生客户端：iPad、Android、桌面端与 Steam Deck（经由 Steam）· 报名 TestFlight →](https://tailremote.com/zh/apps)**

**[官网](https://tailremote.com/zh)** &nbsp;·&nbsp; **[文档](https://tailremote.com/zh/docs)** &nbsp;·&nbsp; **[对比 UU 远程](https://tailremote.com/zh/compare/uu-remote)** &nbsp;·&nbsp; **[实测第一](https://tailremote.com/blog/fastest-remote-desktop-benchmark)** &nbsp;·&nbsp; **[Mac 评测](https://tailremote.com/blog/best-remote-desktop-for-mac-benchmark)** &nbsp;·&nbsp; **[赞助](https://buymeacoffee.com/lewisorton)**

<sub>
<a href="../../README.md">English</a> ·
<b>简体中文</b> ·
<a href="README.zh-TW.md">繁體中文</a> ·
<a href="README.ja.md">日本語</a> ·
<a href="README.ko.md">한국어</a> ·
<a href="README.de.md">Deutsch</a> ·
<a href="README.fr.md">Français</a> ·
<a href="README.es.md">Español</a> ·
<a href="README.pt.md">Português</a>
</sub>

<br /><br />

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/hero-light.svg" />
  <img src="../assets/hero-dark.svg" width="900" alt="TailRemote: 小于 0.5 MB 的 macOS、Windows 与 Linux (Wayland) 原生被控端，通过 P2P WebRTC 向任意浏览器串流 120fps 硬件 HEVC" />
</picture>

</div>

<br />

> 现代浏览器早已原生支持 WebRTC 硬件 HEVC 解码，你的设备之间也早已有了加密的 WireGuard 隧道。但远程桌面软件依然要求你安装上百 MB 的 Electron 客户端、注册云端账号、经过第三方中转服务器。
>
> **TailRemote 就是那块缺失的 0.5 MB 原生被控端。** 在 macOS、Windows 或 Linux (Wayland) 上安装后，用任意电脑、iPad 或手机浏览器打开链接或扫码即可直连，最高 120fps，端到端 P2P。

<br />

## 快速开始

让你的 Agent 自动安装：

```text
请阅读 https://tailremote.com/SKILL.zh.md 并在这台电脑上安装 TailRemote。
```

或者，如果你更习惯传统方式：

| 平台 | 系统要求 | 直接下载 |
| :--- | :--- | :--- |
| **macOS** | macOS 13.0+ (Apple Silicon) | [TailRemote-arm64.dmg](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-arm64.dmg) (0.57 MB) · [R2 镜像](https://dl.tailremote.com/releases/latest/TailRemote-arm64.dmg) |
| **Windows** | Windows 10 / 11 (x64) | [TailRemote-windows-x64-setup.exe](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64-setup.exe) (0.53 MB) · [便携版 .zip](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64.zip) · [R2 镜像](https://dl.tailremote.com/releases/latest/TailRemote-windows-x64-setup.exe) |
| **Linux** | Wayland · Arch (x86_64) · Ubuntu / Debian (amd64 / arm64) | [Arch `.pkg.tar.zst` & Ubuntu/Debian `.deb`](https://github.com/LewisOrton/tailremote/releases/latest) (~0.30 MB) · [支持矩阵](../../linux/README.md) |

1. **安装被控端**：macOS 将 **TailRemote.app** 拖入 `/Applications` 并授予**屏幕录制**与**辅助功能**权限；Windows 运行单文件安装程序（详见 [windows/README.md](../../windows/README.md)）；Linux (Wayland) 安装 `.pkg.tar.zst` 或 `.deb` 包并启用 `tailremote-host.service`（完整支持矩阵见 [linux/README.md](../../linux/README.md)）。
2. **开启 HTTPS 证书**：在 [Tailscale 控制台](https://login.tailscale.com/admin/dns) 开启 HTTPS 证书；或切换为**局域网 / VPN** 模式，兼容本地局域网、Headscale、NetBird、ZeroTier 或自建 WireGuard。
3. **打开即连**：在任意浏览器访问 `https://<你的主机名>.ts.net:7443`，或直接扫描 TailRemote 窗口中的二维码；无需安装 TailRemote 控制端（Tailscale 模式需控制设备已接入 tailnet，局域网 / VPN 模式直接打开）。

> **严格的 Tailscale 权限 / 防火墙：** Web 界面使用 `tcp:7443`，WebRTC 媒体使用临时点对点 UDP（`udp:*`）。请同时放行控制端到被控端的这两个通道，避免 ICE 卡在 `checking`。

<br />

## 对比

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/compare-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/compare-light.svg" />
  <img src="../assets/compare-dark.svg" width="800" alt="TailRemote 与 TeamViewer、RustDesk、Parsec 和 Moonlight + Sunshine 的功能对比" />
</picture>
</div>

<details>
<summary>查看完整文字对比表</summary>

| | **TailRemote** | TeamViewer | RustDesk | Parsec | Moonlight + Sunshine |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **浏览器控制端（免装应用）** | **任意浏览器** | 付费 / 需账号 | Pro / 预览 | Chromium（Windows 被控端） | 不支持 |
| **被控端体积** | **~0.5 MB** (macOS / Win / Linux) | 65–200 MB | 26–89 MB | 安装后 50–120 MB（下载器 3–5 MB） | 10–43 MB (Sunshine) |
| **无需账号 / 无付费墙** | **支持** (AGPL-3.0, P2P) | 付费 / 弹窗 | **支持** (自建) | 需账号 / Warp 付费 | **支持** |
| **120fps 硬件 HEVC** | **支持** | 不支持 (最高 60fps) | **支持** | **支持** | **支持** |
| **虚拟显示器 + 分辨率匹配** | **支持** (macOS / Win / Linux) | 付费 / 受限 | 仅 Windows | Windows（额外功能付费） | 外部 VDD |
| **远程解锁（锁屏 / UAC）** | **支持** | **支持** | **支持** | **支持** | **支持** |
| **Agent 友好** | **支持** (CLI + `SKILL.md`) | 不支持 | 不支持 | 不支持 | 不支持 |
| **Linux 被控端** | **支持** (Wayland · [支持矩阵](../../linux/README.md)) | **支持** | **支持** | 仅客户端 | **支持** |
| **HDR10 串流** | **支持** (Windows) | 不支持 | 不支持 | 不支持 | **支持** |
| **临时远程协助（无需 VPN）** | 不支持 | **支持** | **支持** | 需账号 | 不支持 |
| **4:4:4 色度** | 不支持 (4:2:0) | 不支持 | **支持** | 付费（Warp） | **支持** |
| **手柄** | 不支持 | 不支持 | 不支持 | **支持** | **支持** |

</details>

<br />

## 技术架构

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/arch-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/arch-light.svg" />
  <img src="../assets/arch-dark.svg" width="900" alt="TailRemote 零中转 P2P 架构：任意浏览器通过 Tailscale WireGuard 或局域网以 WebRTC DTLS/SRTP 直连 macOS、Windows 或 Linux 被控端，无需云端中转服务器" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/stack-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/stack-light.svg" />
  <img src="../assets/stack-dark.svg" width="900" alt="TailRemote 无框架原生软件架构：采用 ScreenCaptureKit、DXGI 与 Wayland/PipeWire 抓屏，VideoToolbox、NVENC/AMF/QSV 与 VA-API 硬件 HEVC 编码及自研 TailRTC，不依赖 Electron 或 Qt" />
</picture>
</div>

<br />

- **自研纯 C WebRTC 引擎（`TailRTC`）**：以精巧的 C11 协议栈（[`tailrtc/`](../../tailrtc/README.md)）替代庞大的 Google `libwebrtc`，支持硬件 HEVC/H.264 视频（`VideoToolbox`、NVENC、AMF、QuickSync、VA-API）、Opus 音频（macOS 使用 Apple `AudioToolbox`，Windows 与 Linux 使用内置 `TailOpus`）、拥塞控制与数据通道，将签名后的 macOS `.dmg` 压到 **`0.57 MB`**。
- **零框架原生被控端**：直接基于操作系统原生 API 编写：macOS 为纯 AppKit + `Network.framework`，Windows 为纯 Win32/Direct2D + Winsock2（`0.53 MB` 安装器），Linux 为纯 C11 原生 Wayland Hub 界面、PipeWire 音频、Wayland/Portal 抓屏与输入、剪贴板、自动亮屏与防休眠以及网络唤醒（Wake-on-LAN，详见 [linux/README.md](../../linux/README.md)）。无 WebView、无 FFmpeg、无第三方运行时 DLL。
- **为桌面与触控而生**：macOS 与 Windows 自动以无边框独立应用窗口打开，Linux 提供原生 Wayland Hub 界面；手机与平板端提供流畅本地光标、支持单手按住滑动拖拽的悬浮触控栏、随系统自适应的修饰键（`⌘ ⌃ ⌥ ⇧` / `Ctrl Win Alt`）、**拉满** / **省流** 串流模式以及三区拖拽文件传输（**下载**、**桌面**、**剪贴板**）。
- **虚拟显示器与远程解锁**：无显示器 Mac 原生创建 HiDPI Retina 虚拟屏，Windows 一键安装开源虚拟显示器驱动（带 SHA-256 校验），Linux 原生支持虚拟显示器（Hyprland、Sway、GNOME 与 KDE Plasma 6），并通过仅监听本地的轻量后台服务（`SMAppService` / Windows 服务）支持锁屏与 UAC 远程输入。

<br />

## CLI 与 AI Agent 自动化

macOS、Windows 和 Linux 均内置纯文本输出的 `tailremote` CLI，方便人与 AI Agent 直接读取（完整 Agent 指引见 [SKILL.md](../../SKILL.md)）：

```sh
tailremote start                                           # 静默启动被控端并输出访问链接 (Linux: tailremote up)
tailremote status                                          # 查询链接、显示器、权限、会话与在线节点
tailremote wake <peer|mac>                                 # 通过局域网或 Tailnet 中继唤醒休眠节点 (macOS / Windows)
tailremote display add --width 1920 --height 1080 --hidpi  # 创建 2x HiDPI 虚拟显示器 (macOS)
tailremote stop                                            # 停止被控端 (Linux: systemctl --user stop tailremote-host.service)
```

<details>
<summary><b>从源码构建与开发</b></summary>

<br />

```sh
# macOS (Swift 5.10+ / Xcode Command Line Tools)
./macos/install.sh
open ~/Applications/TailRemote.app

# Windows (CMake 3.24+ / Visual Studio 2022 Build Tools)
.\windows\build.ps1 -Architecture x64

# Linux (CMake + Ninja + Wayland + PipeWire + OpenSSL)
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
```

Apple 公证（`macos/release.sh`）、基准测试与端到端测试指南见 **[docs/DEVELOPMENT.md](../DEVELOPMENT.md)**。

</details>

<br />

## 理念

TailRemote 是一个**独立维护的开源项目**（开放源码，不接受外部贡献），代码库由作者严格把控与维护，因此不需要也不接受外部 Pull Request 以及代码补丁或实现建议（外部 PR 会自动关闭）。真正有帮助的参与方式是提交 [Issue](https://github.com/LewisOrton/tailremote/issues)，提供清晰的 Bug 报告与复现步骤、测试用例、真实环境诊断信息（如 `tailremote status`）或功能与设计方向建议。

<br />

## 赞助支持

如果 TailRemote 帮你省下了远控会员费或解决了痛点，欢迎请作者喝杯咖啡，支持后续开发：

[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support%20TailRemote-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=000000)](https://buymeacoffee.com/lewisorton)

---

<div align="center">

<sub>
基于 <a href="../../LICENSE">AGPL-3.0</a> 协议开源 · <a href="../../SECURITY.md">安全策略</a> · <a href="../../THIRD_PARTY_LICENSES.md">第三方许可</a> · 与 Tailscale Inc. 无隶属关系<br />
由 <a href="https://lewiso.com/about">Lewis Orton</a> 构建 · <a href="https://buymeacoffee.com/lewisorton">赞助支持</a>
</sub>

</div>
