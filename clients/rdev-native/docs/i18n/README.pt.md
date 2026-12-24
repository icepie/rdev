<div align="center">

<br />

<img src="../assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote

**O acesso remoto mais rápido. Host nativo de 0,5 MB (macOS · Windows · Linux) via Tailscale e LAN.**

**[Apps nativos: iPad, Android, Desktop e Steam Deck (via Steam) · Entrar no TestFlight →](https://tailremote.com/pt/apps)**

**[Site](https://tailremote.com/pt)** &nbsp;·&nbsp; **[Docs](https://tailremote.com/pt/docs)** &nbsp;·&nbsp; **[1º Benchmark](https://tailremote.com/blog/fastest-remote-desktop-benchmark)** &nbsp;·&nbsp; **[Benchmark Mac](https://tailremote.com/blog/best-remote-desktop-for-mac-benchmark)** &nbsp;·&nbsp; **[Apoiar](https://buymeacoffee.com/lewisorton)**

<sub>
<a href="../../README.md">English</a> ·
<a href="README.zh-CN.md">简体中文</a> ·
<a href="README.zh-TW.md">繁體中文</a> ·
<a href="README.ja.md">日本語</a> ·
<a href="README.ko.md">한국어</a> ·
<a href="README.de.md">Deutsch</a> ·
<a href="README.fr.md">Français</a> ·
<a href="README.es.md">Español</a> ·
<b>Português</b>
</sub>

<br /><br />

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/hero-light.svg" />
  <img src="../assets/hero-dark.svg" width="900" alt="TailRemote: host nativo de menos de 0,5 MB para macOS, Windows e Linux (Wayland) transmitindo HEVC por hardware a 120fps via WebRTC P2P para qualquer navegador" />
</picture>

</div>

<br />

> Todo navegador moderno já decodifica HEVC por hardware sobre WebRTC. Seus dispositivos já compartilham um túnel criptografado do WireGuard. Ainda assim, softwares de acesso remoto continuam exigindo clientes Electron de 100 MB, contas na nuvem e servidores de relay de terceiros.
>
> **TailRemote é o host nativo de 0,5 MB que faltava.** Instale no macOS, Windows ou Linux (Wayland), abra um link ou escaneie o QR code em qualquer computador, iPad ou celular, e sua tela está ali - até 120fps, ponto a ponto.

<br />

## Início rápido

Peça ao seu agente para instalar:

```text
Leia https://tailremote.com/SKILL.md e instale o TailRemote nesta máquina.
```

Ou, se preferir o modo tradicional:

| Plataforma | Requisitos | Download direto |
| :--- | :--- | :--- |
| **macOS** | macOS 13.0+ (Apple Silicon) | [TailRemote-arm64.dmg](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-arm64.dmg) (0,57 MB) · [Mirror R2](https://dl.tailremote.com/releases/latest/TailRemote-arm64.dmg) |
| **Windows** | Windows 10 / 11 (x64) | [TailRemote-windows-x64-setup.exe](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64-setup.exe) (0,53 MB) · [Portátil .zip](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64.zip) · [Mirror R2](https://dl.tailremote.com/releases/latest/TailRemote-windows-x64-setup.exe) |
| **Linux** | Wayland · Arch (x86_64) · Ubuntu / Debian (amd64 / arm64) | [Arch `.pkg.tar.zst` & Ubuntu/Debian `.deb`](https://github.com/LewisOrton/tailremote/releases/latest) (~0,30 MB) · [Matriz de suporte](../../linux/README.md) |

1. **Instale o host** na máquina que deseja controlar - no macOS, arraste **TailRemote.app** para `/Applications` e conceda **Gravação de Tela** e **Acessibilidade**; no Windows, execute o instalador de arquivo único (veja [windows/README.md](../../windows/README.md)); no Linux (Wayland), instale o pacote `.pkg.tar.zst` ou `.deb` e ative `tailremote-host.service` (veja [linux/README.md](../../linux/README.md) para a matriz de suporte completa).
2. **Ative os certificados HTTPS** (*HTTPS Certificates*) no [Console do Tailscale](https://login.tailscale.com/admin/dns) - ou alterne o TailRemote para o modo **LAN / VPN** para redes locais, Headscale, NetBird, ZeroTier ou WireGuard próprio.
3. **Conecte-se** abrindo `https://<your-machine>.ts.net:7443` em qualquer navegador ou escaneando o QR code no TailRemote - sem instalar visualizador TailRemote (no modo Tailscale, o dispositivo precisa estar na tailnet; no modo LAN / VPN, abra diretamente).

> **Permissões Tailscale / firewalls restritivos:** a interface web usa `tcp:7443`, enquanto a mídia WebRTC usa UDP efêmero ponto a ponto (`udp:*`). Libere ambos do cliente para o host para que o ICE não fique preso em `checking`.

<br />

## Comparação

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/compare-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/compare-light.svg" />
  <img src="../assets/compare-dark.svg" width="800" alt="Comparação de recursos do TailRemote com TeamViewer, RustDesk, Parsec e Moonlight + Sunshine" />
</picture>
</div>

<details>
<summary>Ver a tabela comparativa completa</summary>

| | **TailRemote** | TeamViewer | RustDesk | Parsec | Moonlight + Sunshine |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **Visualizador web (sem aplicativo)** | **Qualquer navegador** | Pago / conta | Pro / prévia | Chromium (hosts Windows) | Não |
| **Tamanho do host** | **~0.5 MB** (macOS / Win / Linux) | 65–200 MB | 26–89 MB | 50–120 MB instalado (baixador de 3–5 MB) | 10–43 MB (Sunshine) |
| **Sem conta / sem barreira de pagamento** | **Sim** (AGPL-3.0, P2P) | Pago / pop-ups | **Sim** (Hospedagem própria) | Conta / Warp pago | **Sim** |
| **HEVC por hardware a 120fps** | **Sim** | Não (Máx. 60fps) | **Sim** | **Sim** | **Sim** |
| **Tela virtual + ajuste** | **Sim** (macOS / Win / Linux) | Pago / limitado | Somente Windows | Windows (extras pagos) | VDD externo |
| **Desbloqueio remoto (bloqueio / UAC)** | **Sim** | **Sim** | **Sim** | **Sim** | **Sim** |
| **Pronto para agentes** | **Sim** (CLI + `SKILL.md`) | Não | Não | Não | Não |
| **Host Linux** | **Sim** (Wayland · [matriz](../../linux/README.md)) | **Sim** | **Sim** | Somente cliente | **Sim** |
| **Streaming HDR10** | **Sim** (Windows) | Não | Não | Não | **Sim** |
| **Suporte pontual (sem VPN)** | Não | **Sim** | **Sim** | Conta | Não |
| **Croma 4:4:4** | Não (4:2:0) | Não | **Sim** | Pago (Warp) | **Sim** |
| **Controle** | Não | Não | Não | **Sim** | **Sim** |

</details>

<br />

## Por baixo dos panos

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/arch-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/arch-light.svg" />
  <img src="../assets/arch-dark.svg" width="900" alt="Arquitetura P2P sem relay do TailRemote: qualquer navegador conecta-se diretamente ao host macOS, Windows ou Linux via WebRTC DTLS/SRTP sobre Tailscale WireGuard ou LAN sem servidor na nuvem" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/stack-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="../assets/stack-light.svg" />
  <img src="../assets/stack-dark.svg" width="900" alt="Stack nativo sem frameworks do TailRemote: captura via ScreenCaptureKit, DXGI e Wayland/PipeWire; codificação HEVC por hardware com VideoToolbox, NVENC/AMF/QSV e VA-API; e TailRTC próprio sem Electron ou Qt" />
</picture>
</div>

<br />

- **Motor WebRTC próprio em C puro (`TailRTC`)** - Substitui o pesado `libwebrtc` do Google por uma stack C11 enxuta ([`tailrtc/`](../../tailrtc/README.md)) com vídeo HEVC/H.264 por hardware (`VideoToolbox`, NVENC, AMF, QuickSync, VA-API), áudio Opus (`AudioToolbox` da Apple no macOS, `TailOpus` integrado no Windows e Linux), controle de congestionamento e canais de dados. Reduz o `.dmg` assinado do macOS para **`0,57 MB`**.
- **Hosts nativos sem frameworks** - Escritos diretamente sobre APIs do sistema: AppKit puro e `Network.framework` no macOS, Win32/Direct2D puro e Winsock2 no Windows (instalador de `0,53 MB`), e no Linux interface Hub nativa em Wayland em C11 puro, áudio PipeWire, captura e entrada Wayland/portal, área de transferência, despertar automático de tela com inibição de suspensão e Wake-on-LAN ([linux/README.md](../../linux/README.md)). Sem WebView, FFmpeg nem DLLs externas.
- **Feito para desktop e toque** - Abre janelas independentes sem bordas no macOS e Windows, ou a interface Hub nativa do Wayland no Linux; em celulares e tablets oferece cursor local fluido, controles táteis flutuantes com arraste com uma mão, modificadores por sistema (`⌘ ⌃ ⌥ ⇧` / `Ctrl Win Alt`), modos de transmissão **`Maxxing`** / **`Economia de dados`** e arrastar e soltar em 3 zonas (**Downloads**, **Área de Trabalho**, **Área de Transferência**).
- **Telas virtuais e desbloqueio remoto** - Telas virtuais Retina HiDPI nativas em Macs headless, driver VDD open source em 1 clique com verificação SHA-256 no Windows, telas virtuais nativas no Linux (Hyprland, Sway, GNOME e KDE Plasma 6) e um serviço local minúsculo `SMAppService` LaunchDaemon / Windows Service para tela de bloqueio e UAC.

<br />

## CLI e agentes de IA

macOS, Windows e Linux incluem a CLI `tailremote` com saída em texto simples para pessoas e agentes de IA (veja [SKILL.md](../../SKILL.md)):

```sh
tailremote start                                           # Inicia o host em silêncio e imprime a URL (Linux: tailremote up)
tailremote status                                          # URL, telas, permissões, sessões e dispositivos online
tailremote wake <peer|mac>                                 # Acorda um dispositivo suspenso via LAN ou relay da tailnet (macOS / Windows)
tailremote display add --width 1920 --height 1080 --hidpi  # Cria tela virtual 2x HiDPI (macOS)
tailremote stop                                            # Para o host (Linux: systemctl --user stop tailremote-host.service)
```

<details>
<summary><b>Compilar do código-fonte e desenvolvimento</b></summary>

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

Veja **[docs/DEVELOPMENT.md](../DEVELOPMENT.md)** para notarização Apple (`macos/release.sh`), benchmarks e testes E2E.

</details>

<br />

## Filosofia

TailRemote é um projeto **open-source com visão própria** (não aberto a contribuições externas) mantido em modelo clean-room, portanto Pull Requests externos e sugestões de patches ou implementações de código não são necessários nem aceitos (PRs externos são fechados automaticamente). O que realmente ajuda é abrir uma [Issue](https://github.com/LewisOrton/tailremote/issues) com relatos claros de bugs e passos para reprodução, casos de teste, diagnósticos reais (incluindo `tailremote status`) ou direcionamentos de recursos e design.

<br />

## Apoiar

Se o TailRemote substituiu uma assinatura paga de acesso remoto ou facilitou seu dia, considere apoiar o desenvolvimento contínuo:

[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support%20TailRemote-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=000000)](https://buymeacoffee.com/lewisorton)

---

<div align="center">

<sub>
Licenciado sob <a href="../../LICENSE">AGPL-3.0</a> · <a href="../../SECURITY.md">Segurança</a> · <a href="../../THIRD_PARTY_LICENSES.md">Licenças de terceiros</a> · Sem afiliação com a Tailscale Inc.<br />
Criado por <a href="https://lewiso.com/about">Lewis Orton</a> · <a href="https://buymeacoffee.com/lewisorton">Apoiar</a>
</sub>

</div>
