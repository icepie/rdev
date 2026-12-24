<div align="center">

<br />

<img src="../assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote

**Der schnellste Remote-Desktop. Nativer 0,5-MB-Host (macOS · Windows · Linux) über Tailscale & LAN.**

**[Native Apps: iPad, Android, Desktop & Steam Deck (über Steam) · TestFlight beitreten →](https://tailremote.com/de/apps)**

**[Website](https://tailremote.com/de)** &nbsp;·&nbsp; **[Docs](https://tailremote.com/de/docs)** &nbsp;·&nbsp; **[#1 Benchmark](https://tailremote.com/blog/fastest-remote-desktop-benchmark)** &nbsp;·&nbsp; **[Mac-Benchmark](https://tailremote.com/blog/best-remote-desktop-for-mac-benchmark)** &nbsp;·&nbsp; **[Unterstützen](https://buymeacoffee.com/lewisorton)**

<sub>
<a href="../../README.md">English</a> ·
<a href="README.zh-CN.md">简体中文</a> ·
<a href="README.zh-TW.md">繁體中文</a> ·
<a href="README.ja.md">日本語</a> ·
<a href="README.ko.md">한국어</a> ·
<b>Deutsch</b> ·
<a href="README.fr.md">Français</a> ·
<a href="README.es.md">Español</a> ·
<a href="README.pt.md">Português</a>
</sub>

<br /><br />

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/hero-light.svg" />
  <img src="../assets/hero-dark.svg" width="900" alt="TailRemote: nativer Host unter 0,5 MB für macOS, Windows und Linux (Wayland), streamt 120fps Hardware-HEVC per P2P WebRTC in jeden Browser" />
</picture>

</div>

<br />

> Jeder moderne Browser dekodiert bereits Hardware-HEVC über WebRTC. Deine Geräte teilen sich bereits einen verschlüsselten WireGuard-Tunnel. Dennoch verlangen Remote-Desktop-Tools immer noch 100 MB große Electron-Clients, Cloud-Konten und Drittanbieter-Relays.
>
> **TailRemote ist der fehlende native 0,5-MB-Host.** Installiere ihn auf macOS, Windows oder Linux (Wayland), öffne einen Link oder scanne den QR-Code auf einem Computer, iPad oder Smartphone, und dein Bildschirm ist sofort da - mit bis zu 120fps, Peer-to-Peer.

<br />

## Schnellstart

Lass es von deinem KI-Agenten installieren:

```text
Lies https://tailremote.com/SKILL.md und installiere TailRemote auf diesem Rechner.
```

Oder auf dem traditionellen Weg:

| Plattform | Voraussetzungen | Direkter Download |
| :--- | :--- | :--- |
| **macOS** | macOS 13.0+ (Apple Silicon) | [TailRemote-arm64.dmg](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-arm64.dmg) (0,57 MB) · [R2-Mirror](https://dl.tailremote.com/releases/latest/TailRemote-arm64.dmg) |
| **Windows** | Windows 10 / 11 (x64) | [TailRemote-windows-x64-setup.exe](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64-setup.exe) (0,53 MB) · [Portable .zip](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64.zip) · [R2-Mirror](https://dl.tailremote.com/releases/latest/TailRemote-windows-x64-setup.exe) |
| **Linux** | Wayland · Arch (x86_64) · Ubuntu / Debian (amd64 / arm64) | [Arch `.pkg.tar.zst` & Ubuntu/Debian `.deb`](https://github.com/LewisOrton/tailremote/releases/latest) (~0,30 MB) · [Support-Matrix](../../linux/README.md) |

1. **Host installieren** - unter macOS **TailRemote.app** in `/Applications` ziehen und **Bildschirmaufnahme** sowie **Bedienungshilfen** erlauben; unter Windows das Installationsprogramm ausführen (siehe [windows/README.md](../../windows/README.md)); unter Linux (Wayland) das `.pkg.tar.zst`- oder `.deb`-Paket installieren und `tailremote-host.service` aktivieren (vollständige Support-Matrix in [linux/README.md](../../linux/README.md)).
2. **HTTPS-Zertifikate** („HTTPS Certificates“) in deiner [Tailscale Admin Console](https://login.tailscale.com/admin/dns) aktivieren - oder TailRemote in den **LAN / VPN**-Modus für lokale Netze, Headscale, NetBird, ZeroTier oder eigenes WireGuard schalten.
3. **Verbinden:** Öffne `https://<your-machine>.ts.net:7443` im Browser oder scanne den QR-Code in TailRemote - ohne TailRemote-Viewer-App (im Tailscale-Modus muss das Gerät im Tailnet sein; im LAN-/VPN-Modus direkt öffnen).

> **Restriktive Tailscale-Grants / Firewalls:** Die Web-UI nutzt `tcp:7443`, während WebRTC-Medien dynamisches Peer-to-Peer-UDP (`udp:*`) verwenden. Erlaube beides vom Viewer zum Host, damit ICE nicht bei `checking` hängen bleibt.

<br />

## Vergleich

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/compare-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/compare-light.svg" />
  <img src="../assets/compare-dark.svg" width="800" alt="Funktionsvergleich von TailRemote mit TeamViewer, RustDesk, Parsec und Moonlight + Sunshine" />
</picture>
</div>

<details>
<summary>Vollständige Vergleichstabelle anzeigen</summary>

| | **TailRemote** | TeamViewer | RustDesk | Parsec | Moonlight + Sunshine |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **Browser-Viewer (keine Viewer-App)** | **Jeder Browser** | Kostenpflichtig / Konto | Pro / Vorschau | Chromium (Windows-Hosts) | Nein |
| **Host-Größe** | **~0.5 MB** (macOS / Win / Linux) | 65–200 MB | 26–89 MB | 50–120 MB installiert (3–5 MB Downloader) | 10–43 MB (Sunshine) |
| **Kein Konto / keine Paywall** | **Ja** (AGPL-3.0, P2P) | Kostenpflichtig / Popups | **Ja** (Self-Host) | Konto / Warp kostenpflichtig | **Ja** |
| **120fps Hardware-HEVC** | **Ja** | Nein (max. 60fps) | **Ja** | **Ja** | **Ja** |
| **Virtueller Bildschirm + Anpassung** | **Ja** (macOS / Win / Linux) | Kostenpflichtig / begrenzt | Nur Windows | Windows (Extras kostenpflichtig) | Externes VDD |
| **Fernentsperrung (Sperre / UAC)** | **Ja** | **Ja** | **Ja** | **Ja** | **Ja** |
| **Agent-freundlich** | **Ja** (CLI + `SKILL.md`) | Nein | Nein | Nein | Nein |
| **Linux-Host** | **Ja** (Wayland · [Matrix](../../linux/README.md)) | **Ja** | **Ja** | Nur Client | **Ja** |
| **HDR10-Streaming** | **Ja** (Windows) | Nein | Nein | Nein | **Ja** |
| **Spontaner Support (ohne VPN)** | Nein | **Ja** | **Ja** | Konto | Nein |
| **4:4:4-Chroma** | Nein (4:2:0) | Nein | **Ja** | Kostenpflichtig (Warp) | **Ja** |
| **Gamepad** | Nein | Nein | Nein | **Ja** | **Ja** |

</details>

<br />

## Unter der Haube

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/arch-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/arch-light.svg" />
  <img src="../assets/arch-dark.svg" width="900" alt="TailRemote Zero-Relay-P2P-Architektur: Jeder Browser verbindet sich direkt per WebRTC DTLS/SRTP über Tailscale WireGuard oder LAN mit dem macOS-, Windows- oder Linux-Host ohne Cloud-Server" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/stack-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/stack-light.svg" />
  <img src="../assets/stack-dark.svg" width="900" alt="TailRemote nativer Stack ohne Framework: ScreenCaptureKit, DXGI und Wayland/PipeWire, VideoToolbox, NVENC/AMF/QSV und VA-API Hardware-HEVC sowie eigenes TailRTC ohne Electron oder Qt" />
</picture>
</div>

<br />

- **Eigene reine C-WebRTC-Engine (`TailRTC`)** - Ersetzt Googles mehrere MB großes `libwebrtc` durch einen schlanken C11-Stack ([`tailrtc/`](../../tailrtc/README.md)) mit Hardware-HEVC/H.264-Video (`VideoToolbox`, NVENC, AMF, QuickSync, VA-API), Opus-Audio (Apple `AudioToolbox` auf macOS, integriertes `TailOpus` auf Windows & Linux), Überlastkontrolle und Datenkanälen. Verkleinert die signierte macOS `.dmg` auf **`0,57 MB`**.
- **Native Hosts ohne Frameworks** - Direkt gegen OS-APIs geschrieben: reines AppKit + `Network.framework` auf macOS, reines Win32/Direct2D + Winsock2 auf Windows (`0,53 MB` Installer) sowie eine native C11-Wayland-Hub-UI, PipeWire-Audio, Wayland-/Portal-Capture & -Eingabe, Zwischenablage, automatisches Display-Aufwecken & Ruhezustandssperre und Wake-on-LAN unter Linux ([linux/README.md](../../linux/README.md)). Kein WebView, kein FFmpeg, keine externen DLLs.
- **Für Desktop und Touch gebaut** - Öffnet auf macOS und Windows rahmenlose Desktop-Fenster bzw. unter Linux die native Wayland-Hub-UI; auf Smartphones und Tablets bietet TailRemote einen flüssigen lokalen Cursor, schwebende Touch-Steuerung mit einhändigem Halten-und-Ziehen, OS-abhängige Modifikatortasten (`⌘ ⌃ ⌥ ⇧` / `Ctrl Win Alt`), die Stream-Modi **`Maxxing`** / **`Datensparmodus`** sowie 3-Zonen-Drag-and-Drop (**Downloads**, **Desktop**, **Zwischenablage**).
- **Virtuelle Bildschirme & Fernentsperrung** - Native HiDPI-Retina-Bildschirme auf Headless-Macs, 1-Klick-Installation des Open-Source-VDD auf Windows mit SHA-256-Prüfung, native virtuelle Bildschirme unter Linux (Hyprland, Sway, GNOME und KDE Plasma 6) sowie ein winziger lokaler `SMAppService`-LaunchDaemon / Windows-Dienst für Sperrbildschirm- und UAC-Eingaben.

<br />

## CLI & KI-Agenten

macOS, Windows und Linux liefern eine `tailremote`-CLI mit klarer Klartext-Ausgabe für Menschen und KI-Agenten mit (Details in [SKILL.md](../../SKILL.md)):

```sh
tailremote start                                           # Host lautlos starten & URL ausgeben (Linux: tailremote up)
tailremote status                                          # URL, Displays, Berechtigungen, Sitzungen & Peers
tailremote wake <peer|mac>                                 # Schlafenden Peer per LAN oder Tailnet-Relay wecken (macOS / Windows)
tailremote display add --width 1920 --height 1080 --hidpi  # 2x HiDPI virtuelles Display anlegen (macOS)
tailremote stop                                            # Host stoppen (Linux: systemctl --user stop tailremote-host.service)
```

<details>
<summary><b>Aus dem Quellcode bauen &amp; Entwicklung</b></summary>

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

Anleitungen für Apple-Notarisierung (`macos/release.sh`), Benchmarks und E2E-Tests findest du in **[docs/DEVELOPMENT.md](../DEVELOPMENT.md)**.

</details>

<br />

## Philosophie

TailRemote ist ein **meinungsstarkes Open-Source-Projekt** (ohne externe Code-Beiträge), das im Clean-Room-Ansatz gepflegt wird; externe Pull Requests sowie vorgeschlagene Code-Patches oder Implementierungen werden weder benötigt noch angenommen (externe PRs werden automatisch geschlossen). Wirklich hilfreich ist ein [Issue](https://github.com/LewisOrton/tailremote/issues) mit klaren Fehlerberichten samt Reproduktionsschritten, Testfällen, Diagnosedaten aus der Praxis (einschließlich `tailremote status`) oder Feature- und Design-Ideen.

<br />

## Unterstützen

Wenn TailRemote dir ein kostenpflichtiges Remote-Desktop-Abo erspart hat, unterstütze gerne die Weiterentwicklung:

[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support%20TailRemote-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=000000)](https://buymeacoffee.com/lewisorton)

---

<div align="center">

<sub>
Lizenziert unter <a href="../../LICENSE">AGPL-3.0</a> · <a href="../../SECURITY.md">Sicherheit</a> · <a href="../../THIRD_PARTY_LICENSES.md">Drittanbieter-Lizenzen</a> · Keine Verbindung zu Tailscale Inc.<br />
Entwickelt von <a href="https://lewiso.com/about">Lewis Orton</a> · <a href="https://buymeacoffee.com/lewisorton">Unterstützen</a>
</sub>

</div>
