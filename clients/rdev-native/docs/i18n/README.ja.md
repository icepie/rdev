<div align="center">

<br />

<img src="../assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote

**最速のリモートデスクトップ。0.5 MB ネイティブホスト（macOS · Windows · Linux）、Tailscale・LAN 対応。**

**[ネイティブアプリ：iPad・Android・デスクトップ & Steam Deck（Steam 経由） · TestFlight 参加 →](https://tailremote.com/ja/apps)**

**[公式サイト](https://tailremote.com/ja)** &nbsp;·&nbsp; **[ドキュメント](https://tailremote.com/ja/docs)** &nbsp;·&nbsp; **[ベンチマーク1位](https://tailremote.com/blog/fastest-remote-desktop-benchmark)** &nbsp;·&nbsp; **[Mac ベンチマーク](https://tailremote.com/blog/best-remote-desktop-for-mac-benchmark)** &nbsp;·&nbsp; **[サポート](https://buymeacoffee.com/lewisorton)**

<sub>
<a href="../../README.md">English</a> ·
<a href="README.zh-CN.md">简体中文</a> ·
<a href="README.zh-TW.md">繁體中文</a> ·
<b>日本語</b> ·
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
  <img src="../assets/hero-dark.svg" width="900" alt="TailRemote: 0.5 MB 未満の macOS・Windows・Linux (Wayland) ネイティブホストから最大 120fps ハードウェア HEVC を P2P WebRTC で任意のブラウザへ配信" />
</picture>

</div>

<br />

> 最新のブラウザはすでに WebRTC 上でハードウェア HEVC デコードに対応し、端末間には暗号化された WireGuard トンネルがあります。それでも従来のリモートデスクトップは、100 MB の Electron クライアントやクラウドアカウント、第三者リレーを要求します。
>
> **TailRemote は、そこに欠けていた 0.5 MB のネイティブホストです。** macOS、Windows、または Linux (Wayland) に導入し、PC・iPad・スマートフォンのブラウザでリンクを開くか QR コードを読み取るだけで、最大 120fps の P2P 接続ですぐに画面が表示されます。

<br />

## クイックスタート

AI エージェントにインストールを任せる：

```text
https://tailremote.com/SKILL.md を読んで、このマシンに TailRemote をインストールしてください。
```

従来の手順で手動インストールする場合：

| プラットフォーム | 要件 | 直接ダウンロード |
| :--- | :--- | :--- |
| **macOS** | macOS 13.0+ (Apple Silicon) | [TailRemote-arm64.dmg](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-arm64.dmg) (0.57 MB) · [R2 ミラー](https://dl.tailremote.com/releases/latest/TailRemote-arm64.dmg) |
| **Windows** | Windows 10 / 11 (x64) | [TailRemote-windows-x64-setup.exe](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64-setup.exe) (0.53 MB) · [ポータブル .zip](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64.zip) · [R2 ミラー](https://dl.tailremote.com/releases/latest/TailRemote-windows-x64-setup.exe) |
| **Linux** | Wayland · Arch (x86_64) · Ubuntu / Debian (amd64 / arm64) | [Arch `.pkg.tar.zst` & Ubuntu/Debian `.deb`](https://github.com/LewisOrton/tailremote/releases/latest) (~0.30 MB) · [対応マトリクス](../../linux/README.md) |

1. **ホストを導入** - macOS では **TailRemote.app** を `/Applications` にドラッグして**画面収録**と**アクセシビリティ**を許可します。Windows では単一ファイルインストーラを実行します（詳細は [windows/README.md](../../windows/README.md)）。Linux (Wayland) では `.pkg.tar.zst` または `.deb` パッケージをインストールして `tailremote-host.service` を有効化します（対応マトリクス全文は [linux/README.md](../../linux/README.md) を参照）。
2. **HTTPS 証明書を有効化** - [Tailscale 管理コンソール](https://login.tailscale.com/admin/dns) で HTTPS 証明書を有効にするか、TailRemote を **LAN / VPN** モードへ切り替えます（ローカル LAN、Headscale、NetBird、ZeroTier、カスタム WireGuard 対応）。
3. **接続** - 任意のブラウザで `https://<your-machine>.ts.net:7443` を開くか、TailRemote ウィンドウの QR コードを読み取ります。TailRemote ビューアアプリは不要です（Tailscale モードでは閲覧端末が tailnet に接続済みである必要があり、LAN / VPN モードではそのまま開けます）。

> **厳格な Tailscale ACL / ファイアウォール環境:** Web UI は `tcp:7443` を、WebRTC メディアは動的な P2P UDP（`udp:*`）を使用します。ICE が `checking` で止まらないよう、ビューアからホストへの両方の通信を許可してください。

<br />

## 比較

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/compare-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/compare-light.svg" />
  <img src="../assets/compare-dark.svg" width="800" alt="TailRemote と TeamViewer、RustDesk、Parsec、Moonlight + Sunshine の機能比較" />
</picture>
</div>

<details>
<summary>完全なテキスト比較表を表示</summary>

| | **TailRemote** | TeamViewer | RustDesk | Parsec | Moonlight + Sunshine |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **ブラウザー操作（アプリ不要）** | **すべてのブラウザー** | 有料 / アカウント | Pro / プレビュー | Chromium（Windows ホスト） | 非対応 |
| **ホストサイズ** | **~0.5 MB** (macOS / Win / Linux) | 65–200 MB | 26–89 MB | インストール後 50–120 MB（ダウンローダー 3–5 MB） | 10–43 MB (Sunshine) |
| **アカウント不要 / 課金制限なし** | **対応** (AGPL-3.0, P2P) | 有料 / ポップアップ | **対応** (セルフホスト) | アカウント / Warp は有料 | **対応** |
| **120fps ハードウェア HEVC** | **対応** | 非対応 (最大 60fps) | **対応** | **対応** | **対応** |
| **仮想ディスプレイ + 解像度の一致** | **対応** (macOS / Win / Linux) | 有料 / 制限あり | Windows のみ | Windows（追加機能は有料） | 外部 VDD |
| **リモート解除（ロック / UAC）** | **対応** | **対応** | **対応** | **対応** | **対応** |
| **エージェント対応** | **対応** (CLI + `SKILL.md`) | 非対応 | 非対応 | 非対応 | 非対応 |
| **Linux ホスト** | **対応** (Wayland · [対応表](../../linux/README.md)) | **対応** | **対応** | クライアントのみ | **対応** |
| **HDR10 ストリーミング** | **対応** (Windows) | 非対応 | 非対応 | 非対応 | **対応** |
| **臨時リモートサポート（VPN 不要）** | 非対応 | **対応** | **対応** | アカウント | 非対応 |
| **4:4:4 クロマ** | 非対応 (4:2:0) | 非対応 | **対応** | 有料（Warp） | **対応** |
| **ゲームパッド** | 非対応 | 非対応 | 非対応 | **対応** | **対応** |

</details>

<br />

## 技術アーキテクチャ

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/arch-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/arch-light.svg" />
  <img src="../assets/arch-dark.svg" width="900" alt="TailRemote ゼロリレー P2P アーキテクチャ：任意のブラウザから Tailscale WireGuard または LAN 経由で macOS・Windows・Linux ホストへ WebRTC DTLS/SRTP で直接接続" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/stack-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/stack-light.svg" />
  <img src="../assets/stack-dark.svg" width="900" alt="TailRemote ゼロフレームワーク・ネイティブ構成：ScreenCaptureKit・DXGI・Wayland/PipeWire キャプチャ、VideoToolbox・NVENC/AMF/QSV・VA-API ハードウェア HEVC、独自 TailRTC を採用（Electron / Qt 不使用）" />
</picture>
</div>

<br />

- **C 言語製の独自 WebRTC エンジン（`TailRTC`）** - 巨大な Google `libwebrtc` を小型の C11 スタック（[`tailrtc/`](../../tailrtc/README.md)）で置き換え、ハードウェア HEVC/H.264（`VideoToolbox`、NVENC、AMF、QuickSync、VA-API）、Opus 音声（macOS は Apple `AudioToolbox`、Windows・Linux は内蔵 `TailOpus`）、輻輳制御、データチャネルをサポート。署名済み macOS `.dmg` を **`0.57 MB`** に抑えます。
- **フレームワーク非依存のネイティブホスト** - OS API に直接記述：macOS は AppKit + `Network.framework` のみ、Windows は Win32/Direct2D + Winsock2 のみ（`0.53 MB` インストーラ）、Linux は C11 製のネイティブ Wayland Hub UI、PipeWire 音声、Wayland/ポータルによるキャプチャ＆入力、クリップボード、自動ディスプレイ復帰＆スリープ抑止、Wake-on-LAN を実装（[linux/README.md](../../linux/README.md)）。WebView・FFmpeg・外部 DLL は一切不要です。
- **デスクトップとタッチの両方に最適化** - macOS・Windows ではフレームレスな独立アプリウィンドウ、Linux ではネイティブ Wayland Hub UI で動作。スマートフォン・タブレットでは滑らかなローカルカーソル、片手で長押し＆スライドしてドラッグできるフローティング操作、OS 連動修飾キー（`⌘ ⌃ ⌥ ⇧` / `Ctrl Win Alt`）、**`Maxxing`** / **`Data Saver`** ストリームモード、3 ゾーンのドラッグ＆ドロップ転送（**ダウンロード**、**デスクトップ**、**クリップボード**）を提供します。
- **仮想ディスプレイとリモートロック解除** - ヘッドレス Mac でネイティブ HiDPI Retina 仮想ディスプレイを生成し、Windows では SHA-256 検証付きでオープンソース VDD を 1 クリック導入、Linux ではネイティブ仮想ディスプレイ（Hyprland、Sway、GNOME、KDE Plasma 6）に対応。ロック画面・UAC 入力はローカル専用の極小 `SMAppService` LaunchDaemon / Windows サービスで安全に処理します。

<br />

## CLI と AI Agent 自動化

macOS・Windows・Linux のすべてで、人間にも AI エージェントにも読みやすいプレーンテキスト出力の `tailremote` CLI を同梱しています（詳細は [SKILL.md](../../SKILL.md)）：

```sh
tailremote start                                           # ホストをサイレント起動して URL を表示 (Linux: tailremote up)
tailremote status                                          # URL・ディスプレイ・権限・セッション・ピア一覧を表示
tailremote wake <peer|mac>                                 # LAN または Tailnet リレー経由でスリープ中のピアを起動 (macOS / Windows)
tailremote display add --width 1920 --height 1080 --hidpi  # 2x HiDPI 仮想ディスプレイを作成 (macOS)
tailremote stop                                            # ホストを停止 (Linux: systemctl --user stop tailremote-host.service)
```

<details>
<summary><b>ソースからのビルドと開発</b></summary>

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

Apple 公証（`macos/release.sh`）、ベンチマーク、E2E テスト手順は **[docs/DEVELOPMENT.md](../DEVELOPMENT.md)** を参照してください。

</details>

<br />

## 設計思想

TailRemote は明確な設計方針のもとクリーンルーム方式で開発している**オープンソース（外部コントリビューション非対応）プロジェクト**のため、外部からの Pull Request やコードパッチ・実装案は受け付けていません（外部 PR は自動でクローズされます）。再現手順付きの明確なバグ報告、テストケース、`tailremote status` を含む実環境での診断情報、機能や設計の方向性に関する提案を [Issue](https://github.com/LewisOrton/tailremote/issues) でお寄せいただけると大きな助けになります。

<br />

## サポート

TailRemote が有料リモートデスクトップの代わりになったり日々の作業に役立ったら、今後の開発を応援していただけると嬉しいです：

[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support%20TailRemote-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=000000)](https://buymeacoffee.com/lewisorton)

---

<div align="center">

<sub>
<a href="../../LICENSE">AGPL-3.0</a> ライセンス · <a href="../../SECURITY.md">セキュリティ</a> · <a href="../../THIRD_PARTY_LICENSES.md">サードパーティライセンス</a> · Tailscale Inc. とは提携していません<br />
Built by <a href="https://lewiso.com/about">Lewis Orton</a> · <a href="https://buymeacoffee.com/lewisorton">サポート</a>
</sub>

</div>
