<div align="center">

<br />

<img src="../assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote

**Le bureau à distance le plus rapide. Hôte natif de 0,5 Mo (macOS · Windows · Linux) via Tailscale et LAN.**

**[Apps natives : iPad, Android, Desktop & Steam Deck (via Steam) · Rejoindre TestFlight →](https://tailremote.com/fr/apps)**

**[Site web](https://tailremote.com/fr)** &nbsp;·&nbsp; **[Docs](https://tailremote.com/fr/docs)** &nbsp;·&nbsp; **[N°1 Benchmark](https://tailremote.com/blog/fastest-remote-desktop-benchmark)** &nbsp;·&nbsp; **[Benchmark Mac](https://tailremote.com/blog/best-remote-desktop-for-mac-benchmark)** &nbsp;·&nbsp; **[Soutenir](https://buymeacoffee.com/lewisorton)**

<sub>
<a href="../../README.md">English</a> ·
<a href="README.zh-CN.md">简体中文</a> ·
<a href="README.zh-TW.md">繁體中文</a> ·
<a href="README.ja.md">日本語</a> ·
<a href="README.ko.md">한국어</a> ·
<a href="README.de.md">Deutsch</a> ·
<b>Français</b> ·
<a href="README.es.md">Español</a> ·
<a href="README.pt.md">Português</a>
</sub>

<br /><br />

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/hero-light.svg" />
  <img src="../assets/hero-dark.svg" width="900" alt="TailRemote : hôte natif de moins de 0,5 Mo pour macOS, Windows et Linux (Wayland) diffusant en HEVC matériel à 120 fps via WebRTC P2P vers tout navigateur" />
</picture>

</div>

<br />

> Chaque navigateur moderne décode déjà le HEVC matériel via WebRTC. Vos appareils partagent déjà un tunnel WireGuard chiffré. Pourtant, les logiciels de bureau à distance exigent encore des clients Electron de 100 Mo, des comptes cloud et des relais tiers.
>
> **TailRemote est l'hôte natif de 0,5 Mo qui manquait.** Installez-le sur macOS, Windows ou Linux (Wayland), ouvrez un lien ou scannez un QR code depuis un ordinateur, un iPad ou un téléphone, et votre écran s'affiche instantanément - jusqu'à 120 fps, en pair-à-pair.

<br />

## Démarrage rapide

Demandez à votre agent de l'installer :

```text
Lis https://tailremote.com/SKILL.md et installe TailRemote sur cette machine.
```

Ou, si vous préférez la méthode traditionnelle :

| Plateforme | Prérequis | Téléchargement direct |
| :--- | :--- | :--- |
| **macOS** | macOS 13.0+ (Apple Silicon) | [TailRemote-arm64.dmg](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-arm64.dmg) (0,57 Mo) · [Miroir R2](https://dl.tailremote.com/releases/latest/TailRemote-arm64.dmg) |
| **Windows** | Windows 10 / 11 (x64) | [TailRemote-windows-x64-setup.exe](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64-setup.exe) (0,53 Mo) · [Portable .zip](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64.zip) · [Miroir R2](https://dl.tailremote.com/releases/latest/TailRemote-windows-x64-setup.exe) |
| **Linux** | Wayland · Arch (x86_64) · Ubuntu / Debian (amd64 / arm64) | [Arch `.pkg.tar.zst` & Ubuntu/Debian `.deb`](https://github.com/LewisOrton/tailremote/releases/latest) (~0,30 Mo) · [Matrice de support](../../linux/README.md) |

1. **Installez l'hôte** sur la machine à contrôler - sur macOS, glissez **TailRemote.app** dans `/Applications` et accordez **Enregistrement de l'écran** et **Accessibilité** ; sur Windows, lancez le programme d'installation autonome (voir [windows/README.md](../../windows/README.md)) ; sur Linux (Wayland), installez le paquet `.pkg.tar.zst` ou `.deb` et activez `tailremote-host.service` (voir [linux/README.md](../../linux/README.md) pour la matrice de support complète).
2. **Activez les certificats HTTPS** (*HTTPS Certificates*) dans votre [console Tailscale](https://login.tailscale.com/admin/dns) - ou basculez TailRemote en mode **LAN / VPN** pour les réseaux locaux, Headscale, NetBird, ZeroTier ou une configuration WireGuard personnalisée.
3. **Connectez-vous** en ouvrant `https://<your-machine>.ts.net:7443` dans n'importe quel navigateur ou en scannant le QR code affiché par TailRemote - sans installer de client TailRemote (en mode Tailscale, l'appareil doit être connecté au tailnet ; en mode LAN / VPN, ouvrez directement).

> **Règles Tailscale / pare-feu restrictifs :** l'interface web utilise `tcp:7443`, tandis que le flux WebRTC utilise l'UDP éphémère pair-à-pair (`udp:*`). Autorisez les deux du client vers l'hôte pour éviter qu'ICE ne reste bloqué sur `checking`.

<br />

## Comparatif

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/compare-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/compare-light.svg" />
  <img src="../assets/compare-dark.svg" width="800" alt="Comparaison des fonctionnalités de TailRemote avec TeamViewer, RustDesk, Parsec et Moonlight + Sunshine" />
</picture>
</div>

<details>
<summary>Afficher le tableau comparatif complet</summary>

| | **TailRemote** | TeamViewer | RustDesk | Parsec | Moonlight + Sunshine |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **Visionneuse web (sans application)** | **Tout navigateur** | Payant / compte | Pro / aperçu | Chromium (hôtes Windows) | Non |
| **Taille de l’hôte** | **~0.5 MB** (macOS / Win / Linux) | 65–200 MB | 26–89 MB | 50–120 MB installés (téléchargeur de 3–5 MB) | 10–43 MB (Sunshine) |
| **Sans compte / sans restriction payante** | **Oui** (AGPL-3.0, P2P) | Payant / fenêtres publicitaires | **Oui** (Auto-hébergement) | Compte / Warp payant | **Oui** |
| **HEVC matériel à 120fps** | **Oui** | Non (60fps max.) | **Oui** | **Oui** | **Oui** |
| **Écran virtuel + adaptation** | **Oui** (macOS / Win / Linux) | Payant / limité | Windows uniquement | Windows (options payantes) | VDD externe |
| **Déverrouillage à distance (verrouillage / UAC)** | **Oui** | **Oui** | **Oui** | **Oui** | **Oui** |
| **Adapté aux agents** | **Oui** (CLI + `SKILL.md`) | Non | Non | Non | Non |
| **Hôte Linux** | **Oui** (Wayland · [matrice](../../linux/README.md)) | **Oui** | **Oui** | Client uniquement | **Oui** |
| **Streaming HDR10** | **Oui** (Windows) | Non | Non | Non | **Oui** |
| **Assistance ponctuelle (sans VPN)** | Non | **Oui** | **Oui** | Compte | Non |
| **Chroma 4:4:4** | Non (4:2:0) | Non | **Oui** | Payant (Warp) | **Oui** |
| **Manette** | Non | Non | Non | **Oui** | **Oui** |

</details>

<br />

## Sous le capot

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/arch-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/arch-light.svg" />
  <img src="../assets/arch-dark.svg" width="900" alt="Architecture P2P sans relais de TailRemote : tout navigateur se connecte directement à l'hôte macOS, Windows ou Linux en WebRTC DTLS/SRTP via Tailscale WireGuard ou LAN sans serveur cloud" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/stack-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/stack-light.svg" />
  <img src="../assets/stack-dark.svg" width="900" alt="Pile logicielle native sans framework de TailRemote : capture ScreenCaptureKit, DXGI et Wayland/PipeWire ; encodage matériel HEVC VideoToolbox, NVENC/AMF/QSV et VA-API ; et TailRTC maison sans Electron ni Qt" />
</picture>
</div>

<br />

- **Moteur WebRTC maison en C pur (`TailRTC`)** - Remplace le lourd `libwebrtc` de Google par une pile C11 compacte ([`tailrtc/`](../../tailrtc/README.md)) gérant l'encodage matériel HEVC/H.264 (`VideoToolbox`, NVENC, AMF, QuickSync, VA-API), l'audio Opus (`AudioToolbox` Apple sur macOS, `TailOpus` intégré sur Windows et Linux), le contrôle de congestion et les canaux de données. Réduit le `.dmg` macOS signé à **`0,57 Mo`**.
- **Hôtes natifs sans framework** - Écrits directement sur les API système : AppKit pur et `Network.framework` sur macOS, Win32/Direct2D pur et Winsock2 sur Windows (programme d'installation de `0,53 Mo`), et sur Linux interface Hub native Wayland en C11 pur, audio PipeWire, capture et entrée Wayland/portail, presse-papiers, réveil d'écran automatique avec blocage de mise en veille et Wake-on-LAN ([linux/README.md](../../linux/README.md)). Sans WebView, FFmpeg ni DLL tierce.
- **Pensé pour le bureau et le tactile** - Ouvre une fenêtre d'application sans bordure sur macOS et Windows, ou l'interface Hub native Wayland sur Linux ; sur mobile et tablette, ajoute un curseur local fluide, des contrôles tactiles flottants avec glisser-déposer à une main, des touches modificatrices adaptées à l'OS (`⌘ ⌃ ⌥ ⇧` / `Ctrl Win Alt`), les modes de flux **`Maxxing`** / **`Éco. données`** et le transfert de fichiers en 3 zones (**Téléchargements**, **Bureau**, **Presse-papiers**).
- **Écrans virtuels et déverrouillage à distance** - Écrans virtuels Retina HiDPI natifs sur Mac sans écran, pilote VDD open source en 1 clic avec vérification SHA-256 sur Windows, écrans virtuels natifs sur Linux (Hyprland, Sway, GNOME et KDE Plasma 6), et léger service local `SMAppService` LaunchDaemon / Windows Service pour l'écran de verrouillage et l'UAC.

<br />

## CLI et agents IA

macOS, Windows et Linux embarquent une CLI `tailremote` à sortie texte brute pour humains et agents IA (voir [SKILL.md](../../SKILL.md)) :

```sh
tailremote start                                           # Démarrer l'hôte en silence et afficher l'URL (Linux : tailremote up)
tailremote status                                          # URL, écrans, permissions, sessions et pairs en ligne
tailremote wake <peer|mac>                                 # Réveiller un pair en veille via LAN ou relais Tailnet (macOS / Windows)
tailremote display add --width 1920 --height 1080 --hidpi  # Créer un écran virtuel 2x HiDPI (macOS)
tailremote stop                                            # Arrêter l'hôte (Linux : systemctl --user stop tailremote-host.service)
```

<details>
<summary><b>Compiler depuis les sources et développement</b></summary>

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

Consultez **[docs/DEVELOPMENT.md](../DEVELOPMENT.md)** pour la notarisation Apple (`macos/release.sh`), les benchmarks et les tests E2E.

</details>

<br />

## Philosophie

TailRemote est un projet **open source aux choix affirmés** (non ouvert aux contributions externes) maintenu en interne (clean-room) : les Pull Requests externes ainsi que les correctifs ou propositions d'implémentation de code ne sont ni nécessaires ni acceptés (les PR externes sont fermées automatiquement). Ce qui aide vraiment, c'est d'ouvrir une [Issue](https://github.com/LewisOrton/tailremote/issues) avec des rapports de bugs clairs et leurs étapes de reproduction, des cas de test, des diagnostics réels (y compris `tailremote status`) ou des orientations fonctionnelles et de conception.

<br />

## Soutenir

Si TailRemote a remplacé un abonnement payant ou vous a fait gagner du temps, vous pouvez soutenir le développement :

[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support%20TailRemote-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=000000)](https://buymeacoffee.com/lewisorton)

---

<div align="center">

<sub>
Sous licence <a href="../../LICENSE">AGPL-3.0</a> · <a href="../../SECURITY.md">Sécurité</a> · <a href="../../THIRD_PARTY_LICENSES.md">Licences tierces</a> · Non affilié à Tailscale Inc.<br />
Créé par <a href="https://lewiso.com/about">Lewis Orton</a> · <a href="https://buymeacoffee.com/lewisorton">Soutenir</a>
</sub>

</div>
