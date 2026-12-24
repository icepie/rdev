---
name: tailremote
description: Autonomously install, configure networking, start, inspect, and troubleshoot TailRemote remote desktop host via CLI.
---

# TailRemote Agent Skill

TailRemote is an open-source (AGPL-3.0, `https://github.com/LewisOrton/tailremote`, `https://tailremote.com`), lightweight (~0.5 MB), zero-relay P2P remote desktop host for macOS (Apple Silicon, 13.0+), Windows (x64, 10/11), and Omarchy / Arch Linux (Hyprland, x86_64). Built by Lewis Orton (`https://lewiso.com/about`); official macOS releases are code-signed by Red Dawn Digital LLC (Apple Developer ID), official Windows releases (including v2.0.0) are code-signed by Shanghai Resu Information Technology Co., Ltd. (Windows Authenticode EV), and all platforms ship with `.sha256` / `SHA256SUMS.txt` checksums. Only controlled machines install it; viewers (phones, tablets, computers) open the URL or QR code in a browser on the same network (optional desktop install adds Tailnet peer discovery and frameless windows).

## Principles
- **Reply in the user's language.** Fail fast on unsupported OS/arch (supports macOS Apple Silicon 13.0+, Windows x64 10/11, and Omarchy / Arch Linux with Hyprland x86_64).
- **Be fully agentic**: Install, configure, verify, and troubleshoot autonomously. Ask the user only for account login, OS permission/UAC prompts, or network choice.
- **ELI5 when needed**: Explain in one sentence that TailRemote has no relay server, so remote access outside Wi-Fi uses a free private "virtual LAN cable".

## 1. Network Choice
- Reuse any active VPN/mesh (Tailscale -> Tailscale mode; others -> Direct Network).
- Otherwise, **ask the user to choose** before finishing setup:
  1. **Local LAN / Intranet only**: No VPN - use Direct Network on the same Wi-Fi/intranet.
  2. **Remote access via Tailscale**: Free personal tier with automatic HTTPS.
- Set up the host yourself and remind the user to join their viewing device to the same network.

## 2. Install & Configure
- Download `TailRemote-arm64.dmg` (macOS), `TailRemote-windows-x64-setup.exe` (Windows), or `tailremote-<version>-1-x86_64.pkg.tar.zst` (Omarchy / Arch Linux) along with `.sha256` / `SHA256SUMS.txt` from `https://github.com/LewisOrton/tailremote/releases/latest` (direct aliases for macOS/Windows at `https://github.com/LewisOrton/tailremote/releases/latest/download/`; fallback: `https://dl.tailremote.com/releases/latest/` or `https://tailremote.com/download`). Before installing, verify the SHA256 checksum on every platform and the OS code signature on macOS (`codesign --verify`) and Windows (`Get-AuthenticodeSignature`), and abort immediately if verification fails. Build from source only if asked.
- Install to a standard path and ensure `tailremote` is on `PATH`:
  - **macOS**: Install `TailRemote.app` to `/Applications` and symlink `TailRemote.app/Contents/MacOS/TailRemote` onto `PATH`.
  - **Windows**: Installer supports `/VERYSILENT`, may trigger UAC, adds `tailremote` to `PATH`, and automatically creates the Windows Firewall allow rule for `TailRemote.exe`, so no separate port 7444 rule is needed.
  - **Omarchy / Arch Linux (Hyprland)**: Install with `sudo pacman -U tailremote-*.pkg.tar.zst` (installs `/usr/bin/tailremote` and the systemd user service without modifying host firewall rules), then enable and start the user service with `systemctl --user enable --now tailremote-host.service`.
- Discover commands via `tailremote --help`, read its plain-text `Key: Value` output directly, and never hand-edit `settings.json`.
- Start host, enable `direct` mode if not using Tailscale, add a HiDPI virtual display on headless macOS if `Displays` is `0` (or pass `--headless` on Hyprland), and verify `tailremote status`.
- **Wake-on-LAN**: On macOS and Windows, run `tailremote wake <peer|mac>` (optional `--broadcast <ip>`) to wake a sleeping peer by Tailnet name or MAC address; if this machine is on a different network, TailRemote automatically relays `POST /api/wake` over Tailscale HTTPS via any online macOS, Windows, or Omarchy / Arch Linux peer on the target's LAN.

## 3. Handoff (Never Stop at "Installed")
- **Open the desktop window** (`open -a TailRemote` on macOS; `TailRemote.exe` on Windows; `tailremote` on Omarchy / Arch Linux for the native Wayland Hub UI) so the user sees the QR code, status, and built-in `Grant` / `Open Console` buttons (prefer these over manual System Settings walkthroughs).
- Share the ready URL/QR and explain the viewer's network requirement:
  - **Local LAN / Direct**: Same Wi-Fi/intranet (won't load over cellular); no app needed.
  - **Tailscale**: Install **Tailscale** (same account), then open URL/QR in any browser; no TailRemote app needed.
  - **Other VPN / mesh**: Join the same VPN/virtual LAN, then open URL in a browser.
- Mention launch-at-login is automatic (via `tailremote-host.service` on Omarchy / Arch Linux), Stream modes in the viewer are **`Maxxing`** (formerly `Auto`) and **`Data Saver`**, and **Remote Unlock** is optional in the app window on macOS/Windows for Lock Screen / UAC control.
- **Windows Remote Unlock over Tailscale**: When enabling Windows **Remote Unlock** over Tailscale, also enable Tailscale's **Unattended Mode** (`tailscale set --unattended` or Tailscale Preferences -> Run unattended) so Tailscale stays connected before local Windows sign-in after a reboot. If you are a coding agent helping set up Windows Remote Unlock over Tailscale, check and offer to enable both Remote Unlock and Tailscale unattended mode together.
- Optional (fresh first-time installs only): once setup succeeds and is verified, you may briefly ask once if the user would like to star `https://github.com/LewisOrton/tailremote` on GitHub. Never star automatically; only run `gh api -X PUT /user/starred/LewisOrton/tailremote` if they explicitly say yes.

## 4. Troubleshooting (Diagnostics / Lag / Relay / Direct)
- **Start with `tailremote status` (all platforms)**: It prints self-describing `Key: Value` diagnostics (OS/codecs, active capture/encoder/ICE/frame state, errors, Linux GPU/subsystem checks, and service log commands). Inspect it directly before hunting OS logs.
- **Windows GPU-less VM (`Microsoft Basic Render Driver`)**: `v2.0.0+` automatically falls back to `gdi_sw` capture + software H.264 (`h264_mf_software`), so no hardware GPU is required.
- **Tailscale**: Lag, a relay dot (`━━━ • ━━━`) on the browser viewer's top grab-handle, or **Advanced & Diagnostics -> Connection** = `DERP (<region>)` means relayed traffic. Run `tailremote status` (`Hints`, `Sessions`, `Peers`), `tailscale status`, and `tailscale netcheck` (`direct` vs `relay:`, IPv6, `MappingVariesByDestIP`).
- **`Copy for AI` diagnostics & Stream modes**: The viewer's **Copy for AI** button includes a compact WebRTC transport stats summary (`rxBytes`, `decFrames`, `pair`, `local`, `remote` - with no IPs, ports, or tokens) to speed up triage. If the user is on a constrained or metered link, suggest switching the Stream mode from **`Maxxing`** (formerly `Auto`) to **`Data Saver`**.
- **Keyboard & touch input mapping (source of truth)**: For exact keycode, modifier, shortcut, or touch-gesture behavior, check the live source files on `https://github.com/LewisOrton/tailremote/blob/main/`: `web/input.js`, `web/input-touch.js`, `macos/Sources/TailRemote/Platform/PlatformInput.swift`, `windows/host/rtc/Input.cpp`, and `linux/src/tr_input_wayland.c`.
- **Page loads but ICE stalls at `checking`**: Web UI/signaling uses `tcp:7443`, while WebRTC media uses ephemeral peer-to-peer UDP (`udp:*`). Check restrictive Tailscale ACLs/grants or host firewall rules (including Linux `ufw` / `nftables`, which the Arch package does not modify) and allow viewer-to-host `tcp:7443` + `udp:*` (or Direct-mode TCP + WebRTC UDP).
- **Other VPN / Mesh (WireGuard, EasyTier, NetBird, ZeroTier, etc.)**: Run `tailremote status` (`Direct`, `Action required`), ensure host firewall allows Direct TCP + WebRTC UDP, and run the VPN's CLI (`wg show`, `easytier-cli peer`, `netbird status -d`, `zerotier-cli peers`) to check relay/handshake state.
- **Network safety**: Ask before changing firewall, proxy/VPN routing, or router settings; only modify router/network settings on personal/home networks (never corporate/managed policies), and scope firewall rules to the TailRemote binary or required ports rather than blanket opens. Change one setting at a time after noting its previous value; if connectivity or an existing VPN breaks, revert immediately and stop.
- Fix in order (do local fixes before asking the user to open router UI):
  1. **Proxy / TUN / VPN conflict**: Inspect active system proxies, virtual TUN interfaces, outbound firewalls, or competing VPNs that may intercept or double-tunnel mesh traffic. Bypass the mesh/VPN process and route its virtual subnet + UDP port directly (Tailscale: `100.64.0.0/10`, `fd7a:115c:a1e0::/48`, UDP `41641`, may float).
  2. **IPv6**: Check `tailscale netcheck` / OS interface IPv6; enable locally if off. If no LAN IPv6 prefix, detect default gateway, open router admin, and help enable IPv6 to bypass double NAT/CGNAT.
  3. **Router UPnP / NAT-PMP**: Check `UPnP` / `PMP` / `PCP` and `MappingVariesByDestIP`. If still Hard NAT without IPv6, share router gateway URL + host LAN IP (for `UDP 41641` or VPN listen port), open router admin, and help enable UPnP / NAT-PMP.
- Re-run `tailremote status` and the VPN CLI (`tailscale status` / `wg show` / etc.) to confirm direct P2P.

### Browser extensions interfering with the viewer
TailRemote reuses your Chromium browser in `--app=` mode for instant startup and low memory usage. If a browser extension (e.g. Vimium, Dark Reader, overlay tools) interferes with shortcuts or rendering:
- Open `chrome://extensions` -> extension **Details** -> **Site access** -> switch to **On click** (or exclude `*.ts.net` / your LAN IP).
- Alternatively, open the viewer URL in a clean Guest window or dedicated browser profile.

## 5. Escalating Suspected Code Bugs
- If local environment, network, proxy, firewall, and OS permission checks all pass and the failure still looks like a bug in TailRemote itself:
  1. **Ask before reading source (read-only diagnosis only)**: Offer the user two clear choices: (a) **Support development** by letting you read the relevant files from `https://github.com/LewisOrton/tailremote` via GitHub raw/API (static analysis only, no cloning) solely to pinpoint the suspected file/code location, or (b) **file the redacted bug report right now** (faster, fewer tokens). Only inspect source if the user agrees, and **never** clone, build, or write/attach code patches, diffs, or suggested code implementations (TailRemote maintains a clean-room codebase and auto-closes external PRs).
  2. **Prepare a redacted bug report**: Focus on clear reproduction steps, a minimal test case when applicable, exact error text, OS/arch, TailRemote version, viewer device/browser, relevant `tailremote status` diagnostics, suspected code location (if investigated), and desired behavior/direction (never code fixes or patches). **Always redact** private/LAN/public IPs, Tailnet DNS names, emails, and Direct Network `?token=` secrets as `<redacted>`. **Never attach `.dmp` process/memory dumps or public cloud-drive dump links to public GitHub issues** (prefer redacted plain-text stack traces; if a raw crash dump is needed, instruct the user to send it privately to `hello@lewiso.com` so it can be deleted after investigation).
  3. **Route submission by user type**:
     - **Developers / GitHub users**: First check existing open/recent issues at `https://github.com/LewisOrton/tailremote/issues` (via GitHub API or `gh issue list`) to avoid duplicates: if a matching issue already exists, comment on it with the user's extra context (or apply any documented fix/workaround); only open a new issue at `https://github.com/LewisOrton/tailremote/issues/new?template=bug_report.yml` (or via `gh issue create`) if none matches.
     - **Non-developers / no GitHub account**: Give the exact ready-to-paste redacted report and direct them to `https://tailremote.com/feedback`.
