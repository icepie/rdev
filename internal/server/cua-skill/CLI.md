# Official `cua-driver` CLI setup and usage (Go client / `cua=false`)

Use this guide when `computer action=status` reports `cua=false` (for example, the pure-Go `rdev-client` build without embedded CUA) and the target device provides `shell` access.

> If `computer action=status` reports `cua=true` (Rust `rdev-client-rs`), do **not** install or invoke a standalone CLI—use RDev's embedded `cua` Agent tool per `WORKFLOW.md`.

## 1. Check whether `cua-driver` is already installed

Check the target device via `shell` first so an existing installation or custom wrapper is preserved:

- macOS / Linux:
  ```bash
  command -v cua-driver && cua-driver --version
  ```
- Windows PowerShell:
  ```powershell
  Get-Command cua-driver -ErrorAction SilentlyContinue
  cua-driver --version
  ```

## 2. Official download & installation

If `cua-driver` is not installed and GUI automation with CUA Driver is requested (ask the user before installing software on the host if not already authorized):

- **macOS / Linux**:
  ```bash
  /bin/bash -c "$(curl -fsSL https://cua.ai/driver/install.sh)"
  ```
- **Windows (PowerShell)**:
  ```powershell
  irm https://cua.ai/driver/install.ps1 | iex
  ```
- **Update an existing installation**:
  ```bash
  cua-driver update --apply
  ```
- **Optional (install/update upstream local skill pack on the host)**:
  ```bash
  cua-driver skills install
  cua-driver skills update
  ```

## 3. Preflight verification & tool discovery

Verify the host environment and discover exact tool schemas before invoking actions:

```bash
cua-driver --version
cua-driver status
cua-driver doctor
cua-driver list-tools
cua-driver describe get_window_state
cua-driver describe click
```

## 4. Platform configuration notes

- **macOS**: The installed `CuaDriver.app` requires **Accessibility** and **Screen Recording** permissions (`cua-driver permissions status`). Do not bypass OS prompts; ask the user (or use pre-configured MDM) to approve permissions.
- **Windows**: The daemon must run in an **interactive user desktop session**, not Session 0. Background UIA delivery avoids focus stealing; only retry an action with `delivery_mode:"foreground"` after an explicit `background_unavailable` error.
- **Linux**: Run inside the graphical user session so `cua-driver` shares `DISPLAY`/`WAYLAND_DISPLAY` and the AT-SPI D-Bus session bus (`DBUS_SESSION_BUS_ADDRESS`). For native Wayland, set `CUA_DRIVER_RS_ENABLE_WAYLAND=1`.

## 5. CLI execution & session hygiene

- Prefer targeted accessibility reads (`get_window_state` with `pid`, `window_id`, `query`, and `since:"latest"` for diffs) and act via returned `element_token` values rather than guessing coordinates.
- Batch known sequential actions with `run_steps` (and `observe:{}`) where advertised.
- For multi-call CLI workflows, pass a consistent nonempty, non-`default` `session` label on every call that accepts it, and close the run with `end_session` (do **not** run `cua-driver stop` on a shared daemon).
- Verify meaningful outcomes with fresh observations (or `computer action=screenshot` when visual confirmation is needed). Never treat `effect:"unverifiable"` or exit code 0 alone as visual proof.
- Upstream reference: [CUA Driver skill (v0.69.0)](https://github.com/trycua/cua/tree/cua-driver-rs-v0.69.0/libs/cua-driver/rust/Skills/cua-driver).
