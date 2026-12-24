<div align="center">

<br />

<img src="../assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote

**最快的遠端桌面。0.5 MB 原生被控端（macOS · Windows · Linux），透過 Tailscale 與區域網路連線。**

**[原生用戶端：iPad、Android、桌面端與 Steam Deck（透過 Steam）· 報名 TestFlight →](https://tailremote.com/zh-tw/apps)**

**[官網](https://tailremote.com/zh-tw)** &nbsp;·&nbsp; **[文件](https://tailremote.com/zh-tw/docs)** &nbsp;·&nbsp; **[實測第一](https://tailremote.com/blog/fastest-remote-desktop-benchmark)** &nbsp;·&nbsp; **[Mac 實測](https://tailremote.com/blog/best-remote-desktop-for-mac-benchmark)** &nbsp;·&nbsp; **[贊助](https://buymeacoffee.com/lewisorton)**

<sub>
<a href="../../README.md">English</a> ·
<a href="README.zh-CN.md">简体中文</a> ·
<b>繁體中文</b> ·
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
  <img src="../assets/hero-dark.svg" width="900" alt="TailRemote: 小於 0.5 MB 的 macOS、Windows 與 Linux (Wayland) 原生主機端，透過 P2P WebRTC 向任意瀏覽器串流 120fps 硬體 HEVC" />
</picture>

</div>

<br />

> 現代瀏覽器早已原生支援 WebRTC 硬體 HEVC 解碼，你的裝置之間也早有加密的 WireGuard 通道。但遠端桌面軟體仍然要求安裝上百 MB 的 Electron 用戶端、註冊雲端帳號與第三方中繼伺服器。
>
> **TailRemote 就是那塊缺失的 0.5 MB 原生主機端。** 在 macOS、Windows 或 Linux (Wayland) 上安裝後，用任意電腦、iPad 或手機瀏覽器開啟連結或掃描 QR Code 即可直連 - 最高 120fps，點對點 P2P。

<br />

## 快速開始

請你的 Agent 自動安裝：

```text
請閱讀 https://tailremote.com/SKILL.md 並在這台電腦上安裝 TailRemote。
```

或者，如果你更習慣傳統方式：

| 平台 | 系統需求 | 直接下載 |
| :--- | :--- | :--- |
| **macOS** | macOS 13.0+ (Apple Silicon) | [TailRemote-arm64.dmg](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-arm64.dmg) (0.57 MB) · [R2 鏡像](https://dl.tailremote.com/releases/latest/TailRemote-arm64.dmg) |
| **Windows** | Windows 10 / 11 (x64) | [TailRemote-windows-x64-setup.exe](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64-setup.exe) (0.53 MB) · [可攜版 .zip](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64.zip) · [R2 鏡像](https://dl.tailremote.com/releases/latest/TailRemote-windows-x64-setup.exe) |
| **Linux** | Wayland · Arch (x86_64) · Ubuntu / Debian (amd64 / arm64) | [Arch `.pkg.tar.zst` & Ubuntu/Debian `.deb`](https://github.com/LewisOrton/tailremote/releases/latest) (~0.30 MB) · [支援矩陣](../../linux/README.md) |

1. **安裝主機端** - macOS 將 **TailRemote.app** 拖入 `/Applications` 並授予**螢幕錄製**與**輔助使用**權限；Windows 執行單檔安裝程式（詳見 [windows/README.md](../../windows/README.md)）；Linux (Wayland) 安裝 `.pkg.tar.zst` 或 `.deb` 套件並啟用 `tailremote-host.service`（完整支援矩陣見 [linux/README.md](../../linux/README.md)）。
2. **啟用 HTTPS Certificates** - 在 [Tailscale 管理主控台](https://login.tailscale.com/admin/dns) 啟用 HTTPS 憑證；或切換為**區域網路 / VPN** 模式，相容本機區網、Headscale、NetBird、ZeroTier 或自建 WireGuard。
3. **開啟即連** - 在任意瀏覽器開啟 `https://<你的主機名稱>.ts.net:7443`，或掃描 TailRemote 視窗中的 QR Code；無需安裝 TailRemote 檢視端（Tailscale 模式需裝置已加入 tailnet，區域網路 / VPN 模式可直接開啟）。

> **嚴格的 Tailscale 權限 / 防火牆：** 網頁介面使用 `tcp:7443`，WebRTC 媒體使用暫時點對點 UDP（`udp:*`）。請同時允許檢視端連往主機端的這兩條通道，避免 ICE 停在 `checking`。

<br />

## 比較

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/compare-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/compare-light.svg" />
  <img src="../assets/compare-dark.svg" width="800" alt="TailRemote 與 TeamViewer、RustDesk、Parsec 和 Moonlight + Sunshine 的功能比較" />
</picture>
</div>

<details>
<summary>查看完整文字比較表</summary>

| | **TailRemote** | TeamViewer | RustDesk | Parsec | Moonlight + Sunshine |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **瀏覽器控制端（免裝應用程式）** | **任意瀏覽器** | 付費 / 需帳號 | Pro / 預覽 | Chromium（Windows 被控端） | 不支援 |
| **被控端大小** | **~0.5 MB** (macOS / Win / Linux) | 65–200 MB | 26–89 MB | 安裝後 50–120 MB（下載器 3–5 MB） | 10–43 MB (Sunshine) |
| **無需帳號 / 無付費牆** | **支援** (AGPL-3.0, P2P) | 付費 / 彈出視窗 | **支援** (自行架設) | 需帳號 / Warp 付費 | **支援** |
| **120fps 硬體 HEVC** | **支援** | 不支援 (最高 60fps) | **支援** | **支援** | **支援** |
| **虛擬顯示器 + 解析度匹配** | **支援** (macOS / Win / Linux) | 付費 / 受限 | 僅 Windows | Windows（額外功能付費） | 外部 VDD |
| **遠端解鎖（鎖定畫面 / UAC）** | **支援** | **支援** | **支援** | **支援** | **支援** |
| **Agent 友善** | **支援** (CLI + `SKILL.md`) | 不支援 | 不支援 | 不支援 | 不支援 |
| **Linux 被控端** | **支援** (Wayland · [支援矩陣](../../linux/README.md)) | **支援** | **支援** | 僅用戶端 | **支援** |
| **HDR10 串流** | **支援** (Windows) | 不支援 | 不支援 | 不支援 | **支援** |
| **臨時遠端協助（無需 VPN）** | 不支援 | **支援** | **支援** | 需帳號 | 不支援 |
| **4:4:4 色度** | 不支援 (4:2:0) | 不支援 | **支援** | 付費（Warp） | **支援** |
| **遊戲控制器** | 不支援 | 不支援 | 不支援 | **支援** | **支援** |

</details>

<br />

## 技術架構

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/arch-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/arch-light.svg" />
  <img src="../assets/arch-dark.svg" width="900" alt="TailRemote 零中繼 P2P 架構：任意瀏覽器透過 Tailscale WireGuard 或區域網路以 WebRTC DTLS/SRTP 直連 macOS、Windows 或 Linux 主機端，無須雲端中繼伺服器" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/stack-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/stack-light.svg" />
  <img src="../assets/stack-dark.svg" width="900" alt="TailRemote 無框架原生軟體架構：採用 ScreenCaptureKit、DXGI 與 Wayland/PipeWire 擷取畫面，VideoToolbox、NVENC/AMF/QSV 與 VA-API 硬體 HEVC 編碼及自製 TailRTC，不依賴 Electron 或 Qt" />
</picture>
</div>

<br />

- **自製純 C WebRTC 引擎（`TailRTC`）** - 以精巧的 C11 協定堆疊（[`tailrtc/`](../../tailrtc/README.md)）取代龐大的 Google `libwebrtc`，支援硬體 HEVC/H.264 視訊（`VideoToolbox`、NVENC、AMF、QuickSync、VA-API）、Opus 音訊（macOS 使用 Apple `AudioToolbox`，Windows 與 Linux 使用內建 `TailOpus`）、壅塞控制與資料通道，將簽章後的 macOS `.dmg` 壓縮至 **`0.57 MB`**。
- **零框架原生主機端** - 直接針對作業系統 API 撰寫：macOS 採用純 AppKit + `Network.framework`，Windows 採用純 Win32/Direct2D + Winsock2（`0.53 MB` 安裝程式），Linux 採用純 C11 原生 Wayland Hub 介面、PipeWire 音訊、Wayland/Portal 擷取與輸入、剪貼簿、自動喚醒螢幕與防止休眠以及網路喚醒（Wake-on-LAN，詳見 [linux/README.md](../../linux/README.md)）。無 WebView、無 FFmpeg、無第三方執行期 DLL。
- **專為桌面與觸控打造** - macOS 與 Windows 自動以無邊框獨立應用程式視窗開啟，Linux 提供原生 Wayland Hub 介面；手機與平板端提供流暢本機游標、支援單手按住滑動拖曳的浮動觸控列、隨系統切換的修飾鍵（`⌘ ⌃ ⌥ ⇧` / `Ctrl Win Alt`）、**`Maxxing`** / **`Data Saver`** 串流模式以及三區拖曳檔案傳輸（**下載**、**桌面**、**剪貼簿**）。
- **虛擬顯示器與遠端解鎖** - 無螢幕 Mac 原生建立 HiDPI Retina 虛擬顯示器，Windows 一鍵安裝開源虛擬顯示器驅動程式（含 SHA-256 驗證），Linux 原生支援虛擬顯示器（Hyprland、Sway、GNOME 與 KDE Plasma 6），並透過極簡僅限本機的 `SMAppService` LaunchDaemon / Windows Service 支援鎖定畫面與 UAC 輸入。

<br />

## CLI 與 AI Agent 自動化

macOS、Windows 與 Linux 均內建純文字輸出的 `tailremote` CLI，方便人與 AI Agent 直接讀取（完整 Agent 說明見 [SKILL.md](../../SKILL.md)）：

```sh
tailremote start                                           # 背景啟動主機端並輸出網址 (Linux: tailremote up)
tailremote status                                          # 查詢網址、顯示器、權限、連線與線上節點
tailremote wake <peer|mac>                                 # 透過區域網路或 Tailnet 中繼喚醒休眠節點 (macOS / Windows)
tailremote display add --width 1920 --height 1080 --hidpi  # 建立 2x HiDPI 虛擬顯示器 (macOS)
tailremote stop                                            # 停止主機端 (Linux: systemctl --user stop tailremote-host.service)
```

<details>
<summary><b>從原始碼建置與開發</b></summary>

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

Apple 公證（`macos/release.sh`）、基準測試與端對端測試指南請參閱 **[docs/DEVELOPMENT.md](../DEVELOPMENT.md)**。

</details>

<br />

## 理念

TailRemote 是一個**有主見的開源（非開放貢獻）專案**，程式碼以潔淨室方式維護，因此不需要也不接受外部 Pull Request 與程式碼修補或實作建議（外部 PR 會自動關閉）。真正有幫助的參與方式是建立 [Issue](https://github.com/LewisOrton/tailremote/issues)，提供清楚的 Bug 回報與重現步驟、測試案例、實際環境診斷資訊（如 `tailremote status`）或功能與設計方向建議。

<br />

## 贊助支持

如果 TailRemote 幫你省下了遠端桌面訂閱費或解決了麻煩，歡迎請作者喝杯咖啡，支持後續開發：

[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support%20TailRemote-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=000000)](https://buymeacoffee.com/lewisorton)

---

<div align="center">

<sub>
依 <a href="../../LICENSE">AGPL-3.0</a> 授權開源 · <a href="../../SECURITY.md">安全性</a> · <a href="../../THIRD_PARTY_LICENSES.md">第三方授權</a> · 與 Tailscale Inc. 無隸屬關係<br />
由 <a href="https://lewiso.com/about">Lewis Orton</a> 打造 · <a href="https://buymeacoffee.com/lewisorton">贊助支持</a>
</sub>

</div>
