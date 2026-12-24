# RDev Native 集成

- 上游仓库：https://github.com/LewisOrton/tailremote
- 上游分支：`main`
- 复制提交：`f35f2523b973c085f096e1505306072e11428e99`
- 复制日期：2026-12-24
- 复制方式：`git archive` 导出上游全部跟踪文件，不含上游 `.git`
- X11 支持移植自 [TailRemote #169](https://github.com/LewisOrton/tailremote/issues/169) 中的 [gooob5/tailremote v2.2.1](https://github.com/gooob5/tailremote/tree/71703160a9ce21c2f13294ca4739c13bb0eb9486)，原始 X11 实现为 `99f035b`。RDev 复用现有采集线程、帧率控制、键位映射和 UTF-8 解码，新增 RandR 显示器枚举、X11 画面采集、XTest 输入和 ICCCM 剪贴板。

## 客户端在 TailRemote 原生源码中的改动

RDev 适配直接写在 TailRemote Linux C 宿主里，不再使用独立的 Go 包装客户端：

- `linux/include/tr_rdev.h`、`linux/src/tr_rdev.c`
  - 通过 libcurl WebSocket 连接 RDev（支持 `ws://` / `wss://`）。
  - 注册为 RDev 设备，上报 `nativeDesktop.backend = "tailremote"`。
  - 持久化 RDev `deviceIdentity` / `reconnectProof` 到 `~/.config/rdev/identity-*.json`。
  - 建立 `/native-desktop-tunnel`，把服务端请求转发到本地 TailRemote HTTP 服务，并改写 Host、Origin 与本地认证头。
  - 实现 RDev 终端 PTY 会话：`new_session`、PTY 输入输出、`resize`、`close`、`exit_code`。
  - 实现 RDev 文件管理：目录列表、创建、删除、递归删除、重命名、上传（支持续传与 SHA-256 校验）、下载。
- `linux/src/main.c`
  - 构建产物为 `rdev-client-nx`，直接按 RDev 客户端方式运行。
  - 同时保留 `tailremote rdev` 子命令和 `tailremote` 兼容入口。
- `linux/src/host/tr_host.c`、`tr_host.h`
  - 支持 `TAILREMOTE_LOCAL_KEY`，并向 RDev 适配层提供回环端口和本地密钥。
- `web/`
  - viewer 支持挂载在 `/native-desktop/<device>/` 前缀下，远程桌面页面、信令和媒体协议保持 TailRemote 原样。

RDev 服务端侧改动：

- `internal/protocol/protocol.go`：增加 `nativeDesktop` 能力字段。
- `internal/server/native_desktop.go`：`/native-desktop-tunnel`、`/native-desktop/<device>/` 代理和鉴权。
- `web/ui/pages/dashboard/DeviceList.tsx`：Native 设备直接打开原生 viewer。
- `web/ui/pages/Desktop.tsx`：`/remote-desktop?device=<native>` 自动跳转到 `/native-desktop/<device>/`，兼容现有 viewer 入口。

## 构建与运行

```bash
cmake -S clients/rdev-native/linux -B /tmp/rdev-native-build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/rdev-native-build --target tailremote -j 4

/tmp/rdev-native-build/rdev-client-nx \
  --server wss://rdev.example.com \
  --id my-device \
  --password '<RDev设备密码>' \
  --web-dir clients/rdev-native/web \
  --no-serve
```

构建同时生成 `tailremote -> rdev-client-nx` 兼容链接。`rdev-client-nx`
直接启动原生宿主和 RDev 适配线程，不再需要 `rdev` 子命令。设备连接后：

- 设备列表通过 `nativeDesktop` 识别原生桌面；
- 点击远程桌面进入 `/native-desktop/<device>/`；
- viewer、SDP/ICE 和媒体继续使用 TailRemote/TailRTC 协议。

### CLI 对齐

`rdev-client-nx` 支持与 RDev 其他客户端一致的参数：

```text
--server/-s  --id/-i  --display-name  --password/-p  --shell/-S
--no-gui  --gui
--no-auto-update  --auto-update BOOL  --update-interval DURATION
--reconnect-min DURATION  --reconnect-max DURATION
--version/-v  --help/-h
```

同时读取 `RDEV_SERVER`、`RDEV_ID`、`RDEV_DISPLAY_NAME`、`RDEV_PASSWORD`、
`RDEV_SHELL`、`RDEV_AUTO_UPDATE`、`RDEV_NO_AUTO_UPDATE`、
`RDEV_UPDATE_INTERVAL`、`RDEV_RECONNECT_MIN`、`RDEV_RECONNECT_MAX`、
`RDEV_RECONNECT_DELAY`；身份文件目录由 `RDEV_IDENTITY_DIR` 覆盖。

`--reconnect-min/max` 已接入 C 适配器重连退避。`--shell`、更新和 GUI 选项
保留为 CLI 兼容参数，对应能力待 RDev 客户端功能移植时接入。
`tailremote rdev` 和 `tailremote up --rdev-server wss://...` 也继续可用。

## 当前边界

- 已实现 Linux 原生宿主的 RDev 注册、原生桌面反向隧道、viewer/API 代理、终端 PTY、文件管理、TCP 端口转发（Linux、Windows、macOS 的 SSH -L 和 -R 均已在本地 RDev 服务端实测）。
- 控制与隧道 WebSocket 对 libcurl easy handle 做串行 I/O 保护，终端输出与文件传输使用二进制分块帧。
- 三平台已补齐 TCP 端口转发和非 PTY exec（stdin/stdout/stderr 分离与退出码已验证）；三平台已接入 SFTP（`subsystem=sftp` 启动系统 `sftp-server`；Linux 与 macOS 已实测上传/下载）；三平台已接入 `host_inspect(processes/process_detail)`（Linux 已通过 inspect API 验证，Windows/macOS 已编译/类型检查）；Linux 与 macOS 已接入 RDev 自动更新协议（canSelfUpdate、HTTPS 查询/下载、Ed25519 验签、原子替换和重启，分别需要发布 rdev-native-linux-<arch>/rdev-native-darwin-<arch> 资产）；Windows 已接入更新协议、WinHTTP HTTPS 下载、内置 orlp/ed25519 验签、版本判断、原子替换和重启；完整性能压测仍待补齐；Agent 桌面自动化租约已接入 native viewer 互斥（Agent 持有时关闭并拒绝 native 隧道，手动接管/释放后可重连）。三平台文件下载已异步化，不再阻塞控制 WebSocket。服务端文件 WS 已将二进制帧改为有界背压等待（文本控制帧仍非阻塞），修复大文件下载被 8MB 队列断连的问题。本地基准：64MB 约 1315 MiB/s、512MB 约 1393 MiB/s，下载期间 host_inspect 延迟约 19–24ms。TURN/中继已接入：viewer 从宿主 `/api/webrtc-config` 读取 `iceServers`，宿主可通过 `TAILREMOTE_ICE_SERVERS`（JSON 数组）或 `TAILREMOTE_TURN_URL/TAILREMOTE_TURN_USERNAME/TAILREMOTE_TURN_CREDENTIAL` 配置 TURN，`TAILREMOTE_ICE_TRANSPORT_POLICY=relay` 可强制中继；Linux 宿主配置接口已实测；本地 coturn + 无头 Chromium 的 relay-only DataChannel 实测成功（relay->relay，pair=1）。
- 远程桌面保留 TailRemote 的 WebRTC 直连；跨 NAT 的 TURN/中继降级尚未接入。
- NX 的 Linux C、Windows C++、macOS Swift 适配器共用 RDev Go 遥测采集器，完整提供硬件画像、CPU 与核心明细、内存、交换区、磁盘、网卡、温度、电池、GPU 和客户端 RSS 采样，以及 `metrics_subscribe`、`host_inspect(profile/processes/process_detail)`。启用 NX Native IO 后，画像与样本使用独立 QUIC 流，订阅和检查命令经 QUIC 下发，控制 WebSocket 仍可在 QUIC 不可用时回退承载监控。
- 远程桌面输入仍由 TailRemote viewer/宿主协议处理，RDev 输入租约和 Agent 桌面控制待接入。
- Windows：仅保留 CLI 目标 `windows/rdev_nx/rdev-client-nx.exe`（WinHTTP WebSocket、ConPTY、Win32 文件、反向隧道），已在 Wine 下通过注册、隧道、终端、文件联调；Windows GUI、面板、安装器和 GUI 构建脚本已移除。
- macOS：新增 Swift CLI 适配器 `macos/rdev_nx/RdevNx.swift`（URLSessionWebSocketTask、POSIX PTY、文件管理、反向隧道），已在 M4 Mac 真机编译并通过真实 RDev 服务端 SSH 终端验证；公网旧服务端尚未部署 `/native-desktop-tunnel`，隧道接口在该服务端返回 404，需部署新版服务端。

## Native release assets

The workflow `.github/workflows/native-client-release.yml` builds `rdev-native-linux-amd64`, `rdev-native-windows-amd64.exe` and `rdev-native-darwin-arm64`, signs every file with `scripts/sign` using `RDEV_UPDATE_SIGNING_KEY`, and uploads the signed assets plus `.sig` files to an existing tag release.

Linux automatic update was exercised end-to-end with `--release-dir` and a generated test key (via `RDEV_UPDATE_PUBLIC_KEY`): signed asset download, Ed25519 verification, atomic replacement, exec restart and replacement script marker all succeeded. Production still uses the embedded RDev release public key and needs published `rdev-native-*` assets.

Windows and macOS update drills were also exercised with local release directories and generated test keys (`RDEV_UPDATE_PUBLIC_KEY`): signed download, Ed25519 verification, executable replacement, restart, and marker execution succeeded on both. Production still uses the embedded RDev public key and needs the native release workflow to publish signed assets.

Windows/Wine 64MB async download benchmark: ~515 MiB/s with concurrent host_inspect latency ~15.5ms.

macOS async download benchmark: 64MB ~501 MiB/s with concurrent host_inspect latency ~17.1ms.
