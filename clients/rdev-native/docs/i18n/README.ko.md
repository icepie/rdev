<div align="center">

<br />

<img src="../assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote

**가장 빠른 원격 데스크톱. Tailscale·LAN 기반 0.5 MB 네이티브 호스트 (macOS · Windows · Linux).**

**[네이티브 앱: iPad · Android · 데스크톱 & Steam Deck(Steam) · TestFlight 신청 →](https://tailremote.com/ko/apps)**

**[웹사이트](https://tailremote.com/ko)** &nbsp;·&nbsp; **[문서](https://tailremote.com/ko/docs)** &nbsp;·&nbsp; **[벤치마크 1위](https://tailremote.com/blog/fastest-remote-desktop-benchmark)** &nbsp;·&nbsp; **[Mac 벤치마크](https://tailremote.com/blog/best-remote-desktop-for-mac-benchmark)** &nbsp;·&nbsp; **[후원](https://buymeacoffee.com/lewisorton)**

<sub>
<a href="../../README.md">English</a> ·
<a href="README.zh-CN.md">简体中文</a> ·
<a href="README.zh-TW.md">繁體中文</a> ·
<a href="README.ja.md">日本語</a> ·
<b>한국어</b> ·
<a href="README.de.md">Deutsch</a> ·
<a href="README.fr.md">Français</a> ·
<a href="README.es.md">Español</a> ·
<a href="README.pt.md">Português</a>
</sub>

<br /><br />

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/hero-light.svg" />
  <img src="../assets/hero-dark.svg" width="900" alt="TailRemote: 0.5 MB 미만 macOS·Windows·Linux (Wayland) 네이티브 호스트에서 최대 120fps 하드웨어 HEVC를 P2P WebRTC로 모든 브라우저에 스트리밍" />
</picture>

</div>

<br />

> 최신 브라우저는 이미 WebRTC 위에서 하드웨어 HEVC 디코딩을 지원하고, 기기 간에는 암호화된 WireGuard 터널이 있습니다. 그럼에도 원격 데스크톱 소프트웨어는 여전히 100 MB짜리 Electron 클라이언트, 클라우드 계정, 제3자 릴레이를 요구합니다.
>
> **TailRemote는 그 빈자리를 채우는 0.5 MB 네이티브 호스트입니다.** macOS, Windows 또는 Linux (Wayland)에 설치하고 PC, iPad, 스마트폰 브라우저에서 링크를 열거나 QR 코드를 스캔하면 최대 120fps P2P로 바로 연결됩니다.

<br />

## 빠른 시작

AI 에이전트에게 설치를 맡겨 보세요:

```text
https://tailremote.com/SKILL.md 를 읽고 이 컴퓨터에 TailRemote를 설치해 주세요.
```

또는 기존 방식대로 직접 설치하려면:

| 플랫폼 | 요구 사항 | 직접 다운로드 |
| :--- | :--- | :--- |
| **macOS** | macOS 13.0+ (Apple Silicon) | [TailRemote-arm64.dmg](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-arm64.dmg) (0.57 MB) · [R2 미러](https://dl.tailremote.com/releases/latest/TailRemote-arm64.dmg) |
| **Windows** | Windows 10 / 11 (x64) | [TailRemote-windows-x64-setup.exe](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64-setup.exe) (0.53 MB) · [포터블 .zip](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64.zip) · [R2 미러](https://dl.tailremote.com/releases/latest/TailRemote-windows-x64-setup.exe) |
| **Linux** | Wayland · Arch (x86_64) · Ubuntu / Debian (amd64 / arm64) | [Arch `.pkg.tar.zst` & Ubuntu/Debian `.deb`](https://github.com/LewisOrton/tailremote/releases/latest) (~0.30 MB) · [지원 매트릭스](../../linux/README.md) |

1. **호스트 설치** - macOS는 **TailRemote.app**을 `/Applications`로 옮긴 뒤 **화면 기록** 및 **손쉬운 사용** 권한을 허용하고, Windows는 단일 설치 파일을 실행합니다([windows/README.md](../../windows/README.md) 참고). Linux (Wayland)에서는 `.pkg.tar.zst` 또는 `.deb` 패키지를 설치한 뒤 `tailremote-host.service`를 활성화합니다(전체 지원 매트릭스는 [linux/README.md](../../linux/README.md) 참고).
2. **HTTPS 인증서 활성화** - [Tailscale 관리 콘솔](https://login.tailscale.com/admin/dns)에서 HTTPS 인증서를 켜거나, 로컬 LAN·Headscale·NetBird·ZeroTier·자체 WireGuard 환경에서는 **LAN / VPN** 모드로 전환하세요.
3. **연결** - 아무 브라우저에서 `https://<your-machine>.ts.net:7443`을 열거나 TailRemote 창의 QR 코드를 스캔하세요. TailRemote 뷰어 앱은 필요 없습니다(Tailscale 모드에서는 기기가 tailnet에 연결되어 있어야 하며 LAN / VPN 모드에서는 바로 열 수 있습니다).

> **엄격한 Tailscale 권한 / 방화벽 환경:** 웹 UI는 `tcp:7443`을, WebRTC 미디어는 임시 P2P UDP(`udp:*`)를 사용합니다. ICE가 `checking`에서 멈추지 않도록 뷰어에서 호스트로의 두 통신을 모두 허용하세요.

<br />

## 비교

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/compare-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/compare-light.svg" />
  <img src="../assets/compare-dark.svg" width="800" alt="TailRemote와 TeamViewer, RustDesk, Parsec, Moonlight + Sunshine의 기능 비교" />
</picture>
</div>

<details>
<summary>전체 텍스트 비교표 보기</summary>

| | **TailRemote** | TeamViewer | RustDesk | Parsec | Moonlight + Sunshine |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **브라우저 뷰어（앱 설치 불필요）** | **모든 브라우저** | 유료 / 계정 | Pro / 미리 보기 | Chromium（Windows 호스트） | 미지원 |
| **호스트 크기** | **~0.5 MB** (macOS / Win / Linux) | 65–200 MB | 26–89 MB | 설치 후 50–120 MB（다운로더 3–5 MB） | 10–43 MB (Sunshine) |
| **계정 불필요 / 유료 제한 없음** | **지원** (AGPL-3.0, P2P) | 유료 / 팝업 | **지원** (자체 호스팅) | 계정 / Warp 유료 | **지원** |
| **120fps 하드웨어 HEVC** | **지원** | 미지원 (최대 60fps) | **지원** | **지원** | **지원** |
| **가상 디스플레이 + 해상도 맞춤** | **지원** (macOS / Win / Linux) | 유료 / 제한적 | Windows만 | Windows（추가 기능 유료） | 외부 VDD |
| **원격 잠금 해제（잠금 / UAC）** | **지원** | **지원** | **지원** | **지원** | **지원** |
| **에이전트 친화적** | **지원** (CLI + `SKILL.md`) | 미지원 | 미지원 | 미지원 | 미지원 |
| **Linux 호스트** | **지원** (Wayland · [지원 표](../../linux/README.md)) | **지원** | **지원** | 클라이언트만 | **지원** |
| **HDR10 스트리밍** | **지원** (Windows) | 미지원 | 미지원 | 미지원 | **지원** |
| **임시 원격 지원（VPN 불필요）** | 미지원 | **지원** | **지원** | 계정 | 미지원 |
| **4:4:4 크로마** | 미지원 (4:2:0) | 미지원 | **지원** | 유료（Warp） | **지원** |
| **게임패드** | 미지원 | 미지원 | 미지원 | **지원** | **지원** |

</details>

<br />

## 아키텍처 및 내부 구조

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/arch-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/arch-light.svg" />
  <img src="../assets/arch-dark.svg" width="900" alt="TailRemote 제로 릴레이 P2P 아키텍처: 별도 클라우드 서버 없이 모든 브라우저가 Tailscale WireGuard 또는 LAN을 통해 macOS·Windows·Linux 호스트에 WebRTC DTLS/SRTP로 직접 연결" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/stack-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/stack-light.svg" />
  <img src="../assets/stack-dark.svg" width="900" alt="TailRemote 제로 프레임워크 네이티브 스택: ScreenCaptureKit·DXGI·Wayland/PipeWire 캡처, VideoToolbox·NVENC/AMF/QSV·VA-API 하드웨어 HEVC 인코딩, 자체 TailRTC로 Electron·Qt 없이 동작" />
</picture>
</div>

<br />

- **자체 순수 C WebRTC 엔진(`TailRTC`)** - 거대한 Google `libwebrtc`를 경량 C11 스택([`tailrtc/`](../../tailrtc/README.md))으로 대체하여 하드웨어 HEVC/H.264(`VideoToolbox`, NVENC, AMF, QuickSync, VA-API), Opus 오디오(macOS는 Apple `AudioToolbox`, Windows·Linux는 내장 `TailOpus`), 혼잡 제어, 데이터 채널을 지원합니다. 서명된 macOS `.dmg`는 단 **`0.57 MB`**입니다.
- **제로 프레임워크 네이티브 호스트** - OS 네이티브 API로 직접 구현했습니다. macOS는 순수 AppKit + `Network.framework`, Windows는 순수 Win32/Direct2D + Winsock2(`0.53 MB` 설치 파일), Linux는 순수 C11 네이티브 Wayland Hub UI, PipeWire 오디오, Wayland/포털 캡처 및 입력, 클립보드, 자동 디스플레이 깨우기 및 절전 방지, Wake-on-LAN을 지원합니다([linux/README.md](../../linux/README.md)). WebView, FFmpeg, 외부 DLL이 없습니다.
- **데스크톱과 터치 모두에 최적화** - macOS·Windows에서는 프레임 없는 독립 앱 창으로, Linux에서는 네이티브 Wayland Hub UI로 열리며, 모바일·태블릿에서는 부드러운 로컬 커서, 한 손으로 길게 눌러 드래그하는 플로팅 터치 컨트롤, OS 맞춤 보조키(`⌘ ⌃ ⌥ ⇧` / `Ctrl Win Alt`), **`Maxxing`** / **`Data Saver`** 스트림 모드, 3영역 드래그 앤 드롭 파일 전송(**다운로드**, **바탕 화면**, **클립보드**)을 제공합니다.
- **가상 디스플레이 및 원격 잠금 해제** - 헤드리스 Mac에서 네이티브 HiDPI Retina 가상 디스플레이를 생성하고, Windows에서는 SHA-256 검증이 포함된 오픈소스 VDD를 원클릭 설치하며, Linux에서는 네이티브 가상 디스플레이(Hyprland, Sway, GNOME, KDE Plasma 6)를 지원합니다. 잠금 화면과 UAC 입력은 로컬 전용 초소형 `SMAppService` LaunchDaemon / Windows 서비스로 안전하게 처리합니다.

<br />

## CLI 및 AI 에이전트 자동화

macOS, Windows, Linux 모두 사람과 AI 에이전트가 바로 읽을 수 있는 일반 텍스트 출력의 `tailremote` CLI를 제공합니다(자세한 내용은 [SKILL.md](../../SKILL.md)):

```sh
tailremote start                                           # 호스트를 조용히 시작하고 URL 출력 (Linux: tailremote up)
tailremote status                                          # URL, 디스플레이, 권한, 세션 및 온라인 피어 조회
tailremote wake <peer|mac>                                 # LAN 또는 Tailnet 릴레이로 절전 중인 피어 깨우기 (macOS / Windows)
tailremote display add --width 1920 --height 1080 --hidpi  # 2x HiDPI 가상 디스플레이 생성 (macOS)
tailremote stop                                            # 호스트 중지 (Linux: systemctl --user stop tailremote-host.service)
```

<details>
<summary><b>소스에서 빌드 및 개발</b></summary>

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

Apple 공증(`macos/release.sh`), 벤치마크, E2E 테스트 방법은 **[docs/DEVELOPMENT.md](../DEVELOPMENT.md)**를 참고하세요.

</details>

<br />

## 철학

TailRemote는 클린룸 방식으로 유지되는 **오픈소스 프로젝트**이지만 외부 코드 기여(Open Contribution)는 받지 않습니다. 외부 Pull Request나 코드 패치·구현 제안은 받지 않으며(외부 PR은 자동으로 닫힙니다), 재현 단계가 포함된 명확한 버그 리포트, 테스트 케이스, `tailremote status`를 포함한 실제 환경 진단 정보, 기능 및 설계 방향 제안을 [Issue](https://github.com/LewisOrton/tailremote/issues)로 남겨 주시면 큰 도움이 됩니다.

<br />

## 후원하기

TailRemote가 유료 원격 데스크톱 구독을 대체하거나 도움이 되었다면 앞으로의 개발을 응원해 주세요:

[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support%20TailRemote-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=000000)](https://buymeacoffee.com/lewisorton)

---

<div align="center">

<sub>
<a href="../../LICENSE">AGPL-3.0</a> 라이선스 · <a href="../../SECURITY.md">보안</a> · <a href="../../THIRD_PARTY_LICENSES.md">서드파티 라이선스</a> · Tailscale Inc.와 제휴 관계가 아닙니다<br />
Built by <a href="https://lewiso.com/about">Lewis Orton</a> · <a href="https://buymeacoffee.com/lewisorton">후원하기</a>
</sub>

</div>
