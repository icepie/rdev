# 客户端安装与升级

[文档中心](README.md) · [部署服务端](deployment.md) · [设备接入与操作](workflows.md)

## 选择安装方式

先在[发行版列表](https://github.com/icepie/rdev/releases)中查找目标平台对应的资产。各个平台的发布节奏不同，展开版本的 Assets 确认文件名。示例中的 `rdev.example.com` 代表你自己部署并信任的服务端。

| 设备 | 建议入口 |
| --- | --- |
| Linux、macOS、Windows | 先试默认 Go 客户端。按操作系统和 CPU 架构下载 `rdev-client-<系统>-<架构>`，Windows 带 `.exe` |
| 需要 NX 原生桌面和 QUIC | 下载对应的 `rdev-native-*` 资产。macOS 和 Windows 另需原生桌面宿主。[NX 构建与接入](../clients/rdev-native/RDEV_INTEGRATION.md#构建与发布) |

NX 发行资产是免安装的独立文件。解压后直接在终端运行对应的适配器和桌面宿主，不注册系统服务。
| 需要 GPU 桌面或特定 Rust 功能 | 下载 [Rust 客户端](../clients/rdev-client-rs/README.md)并保留解压后的运行库，或用脚本选择 `--client rs` |
| Android 交互式终端 | [Termux](android-termux.md) 中使用 Go 或 Rust 命令行客户端 |
| Android 屏幕和输入控制 | 安装 [Android APK](android-apk.md#run-steps)，按需授予录屏和辅助功能权限 |

## 使用二进制文件

下载后将 Go 二进制重命名为 `rdev-client`。在 Linux 或 macOS 的 Bash 中执行以下命令。Windows 可以运行 `rdev-client.exe` 使用图形界面，或加 `--no-gui` 使用命令行。

```bash
chmod +x rdev-client
read -rsp '设备密码: ' device_password
echo
./rdev-client --server wss://rdev.example.com --id build-01 \
  --display-name 构建节点 --password "${device_password:?请设置非空密码}" --no-gui
```

| 参数 | 环境变量 | 用法 |
| --- | --- | --- |
| `--server` / `-s` | `RDEV_SERVER` | 多个入口以逗号分隔，按顺序尝试，如 `wss://a.example.com,wss://b.example.com` |
| `--id` / `-i` | `RDEV_ID` | SSH 用户名，省略时生成并持久保存短 ID |
| `--display-name` | `RDEV_DISPLAY_NAME` | 仪表盘显示名，默认使用主机名 |
| `--shell` / `-S` | `RDEV_SHELL` | 指定 Shell，如 `/bin/bash` |
| `--reconnect-min` / `--reconnect-max` | `RDEV_RECONNECT_MIN` / `RDEV_RECONNECT_MAX` | 自动重连退避范围，默认 1 秒至 30 秒 |

Go 客户端将裸 `host:port` 解释为 TCP，`udp://` 是 `kcp://` 的别名。可信内网可用 `tcp://host:8081,kcp://host:8082,ws://host:8080`。跨不可信网络时，每个候选入口都应使用受保护的传输方式。改变入口前先检查[身份文件与重连规则](deployment.md#设备身份与撤销)。

## 从自己的服务端获取脚本

仪表盘可以按设备系统生成安装命令。以下示例先下载脚本，检查来源与内容后再执行。脚本的随机密码选项会生成 21 位字母数字密码，显式密码优先。请在私密终端保存连接信息。

**Linux / macOS / Termux**

```bash
curl -fsSL https://rdev.example.com/run.sh -o run.sh
sh run.sh --server wss://rdev.example.com --id build-01 --random-password
```

**Windows PowerShell**

```powershell
Invoke-WebRequest -Uri https://rdev.example.com/run.ps1 -OutFile .\run.ps1
. .\run.ps1
RDev -Server wss://rdev.example.com -Id qa-win -RandomPassword
```

`run.sh` / `run.ps1` 不要求 OpenSSL 或额外验签器，也不下载或校验 `.sig`；缓存保留原始包，ZIP/tar 包每次重新解压以保留运行依赖。脚本只做非空、错误页面或文件头等基本格式检查，不保证下载或缓存内容的真实性，请仅使用可信脚本与下载源。Win7/PowerShell 2 的 WinHTTP/TLS 回退保持不变。内置自动更新独立校验 Ed25519 签名。

一键脚本默认会在服务端代理、GitHub 镜像和 `github.com` 之间回退。`run.sh --server-only`（PowerShell 为 `-ServerOnly`）只从 RDev 服务端的 `/download-release-proxy` 流式下载，跳过镜像与 `github.com`；Web UI 的“仅从服务端下载”开关打开后，复制的命令会自动带上该参数。服务端配置 `--release-dir` 时客户端资产完全由服务端本地提供；未配置时由服务端代为访问上游。

如果临时目录挂载为 `noexec`，`run.sh` 会按顺序探测 `${TMPDIR:-/tmp}`、`$HOME/.cache/rdev`、`/var/tmp` 和 `/tmp`，选取可写且可执行的目录。全部不可用时，将 `TMPDIR` 指向可执行的文件系统。

## 自动更新

支持内置更新的 Go 发行版默认启用自动更新。启动 1 分钟后开始检查 GitHub latest release，之后每 1 分钟轮询一次。Go 客户端/服务端发现新版本后会下载当前平台/架构对应资产，使用 `github.com/minio/selfupdate` 替换当前二进制并重启进程。Rust 客户端同样支持 `--no-auto-update`、`--auto-update`、`--update-interval` 和 `RDEV_UPDATE_PROXY`，会下载对应 `rdev-client-rs-*` 归档并替换当前可执行文件；归档内的 DLL/sidecar 仍由安装脚本或服务包装器负责部署。

**更新包签名校验**：下载链路经过第三方 GitHub 代理，客户端内置公钥（Go 与 Rust updater 相同）在替换二进制前验证 ed25519 签名，签名缺失或不匹配会拒绝更新。Go、Rust 与 Android 正式发布 CI 使用 `scripts/sign` 为每个资产生成 `<资产名>.sig`；缺少 `RDEV_UPDATE_SIGNING_KEY` 时直接失败，不上传无签名资产。维护者需要在仓库 Secrets 中配置该密钥（base64 编码的 64 字节 ed25519 私钥，可用 `go run ./scripts/sign -generate` 生成密钥对，并将对应公钥同步到 Go/Rust updater）。分支构建不要求发布密钥。Android 的旁路资产签名不代替 APK 自身的安装签名，现有 debug APK 构建类型不变。**未签名的旧 Release 资产不能被启用验签的客户端自动更新接受**。`RDEV_UPDATE_PROXY` 仅接受 `https://` 前缀（仅本地测试允许 loopback 的 `http://`）。

签名密钥已于 2026-11-15 轮换；Go/Rust 内置新公钥的 SHA-256 指纹为 `57bf24ad70845431d49dc9a3519284856378f7b32a02fd69b554bfd4189d32bb`。只信任旧公钥的客户端/服务端需要手动升级一次到采用新公钥的版本，不能通过关闭验签绕过。Actions Secret 不可回读，请通过受控轮换维护，不要将私钥写入源码、日志或聊天。

通过 `--no-auto-update` 关闭内置更新，通过 `--update-interval 10m` 调整检查间隔。Go 客户端和服务端还读取 `RDEV_AUTO_UPDATE`、`RDEV_UPDATE_INTERVAL`。环境变量会覆盖对应命令行选项。容器部署应通过镜像更新。

`RDEV_UPDATE_PROXY` 指定 GitHub 下载前缀。标准代理使用 `HTTP_PROXY`、`HTTPS_PROXY` 和 `NO_PROXY`，也会影响 WebSocket 主连接。WSS 使用 `HTTPS_PROXY`，WS 使用 `HTTP_PROXY`。原生 TCP/KCP 直连不走 HTTP 代理。

## Windows 兼容性

- Windows 10/11 的实验 Rust 客户端优先使用 `portable-pty`/ConPTY，失败后退回 pipe shell。
- Windows 10 build 17763（1809）之前没有 ConPTY；`run.ps1` 会自动下载 WinPTY 后再启动交互终端。
- 原生 32 位 Windows 会自动下载 `rdev-client-windows-386.exe`；32 位 PowerShell 运行在 64 位 Windows 上仍会正确下载其原生 `amd64`/`arm64` 客户端。
- Windows `run.ps1` 未指定 `-Version` 时按所选客户端及架构的精确资产查找最新稳定版本，并将下载地址和缓存固定到同一 tag；不会因仅发布其他客户端而误取仓库全局 `latest`。服务端 `/api/release/latest?asset=<文件名>` 及两个下载端点同样按资产解析，指定版本保持原样、缺少资产时失败。回归：`pwsh -NoProfile -File scripts/test-runner-release.ps1`；加 `-Live` 可查询真实元数据并下载 Windows Go 包检查 PE 文件头（不启动客户端）。
- Windows 7/8/8.1 的 Go `run.ps1` 会自动下载 WinPTY 运行时，并通过同一套 GitHub 代理前缀重试。
- Windows 7 的默认 PowerShell 2.0/.NET 2.0 无法通过 `ServicePointManager` 设置 TLS 1.2。首页 Win7 安装命令使用原生 WinHTTP，安装脚本的版本查询和文件下载也提供 WinHTTP 回退，保留证书校验和 HTTPS。系统仍需支持 TLS 1.2（Windows 7 SP1 及相关更新、有效根证书）；未更新的系统不能仅通过修改脚本获得 TLS 支持。
- Rust `rdev-client-rs` 的 Win7 包会自动探测并打包 `winpty.dll`/`winpty-agent.exe`；运行时也会从 `RDEV_WINPTY_DIR`、程序目录和 `PATH` 探测 WinPTY。
- Win7/Win8 上 Rust PTY 优先 WinPTY，失败后退回 pipe shell；Win10/Win11 上优先 ConPTY，失败后退回 pipe shell。
- Win7 运行 Go 客户端请使用 XTLS `go-win7` 工具链构建，例如 `GO_WIN7=/path/to/go-win7/bin/go make win7-go-client win7-service-wrapper`。
- Windows 服务不要直接托管客户端 EXE；使用 `rdev-service-wrapper.exe`，并在配置中设置 `interactive: true`，让服务在活动登录用户桌面启动客户端，避免桌面截图出现 Session 0 的 `Access is denied`。

请在限制读取权限的服务配置中提供实际密码，并替换示例路径和地址。以下示例使用交互式服务包装器。

```json
{
  "workDir": "C:\\Windows\\Temp\\rdev-services\\go",
  "log": "C:\\Windows\\Temp\\rdev-services\\go-service.log",
  "interactive": true,
  "command": ["C:\\Windows\\Temp\\rdev-services\\go\\rdev-client.exe", "--server", "wss://rdev.example.com", "--id", "win7-go-svc", "--password", "<替换为设备专用密码>", "--no-auto-update"]
}
```

## Rust 桌面与原生工具

- GPU 桌面采用 RDev/Weylus 风格：`rdev-client-rs` 可通过 `embedded-rdev-desktop` feature 内置启动 vendored RDev 桌面 HTTP/WS 服务并连接 `/gpu-desktop-tunnel`，服务端通过 `/gpu-desktop/<device>/` 代理浏览器流量；服务端只做鉴权和隧道转发。HTTP 代理按流增量转发：响应头解析后直接流式回传，只有需要改写的 HTML/JS 才缓冲（上限 8 MiB，超出即 502）；请求体上限 32 MiB 且带读取截止时间，超限返回 413；上游在响应中途断开时中止连接，而不是让浏览器把截断正文当成完整响应。
- 原生 CUA 工具由 Rust 客户端提供：顶层 `cua` 工具先以 `action=tools` 返回精简目录，再用 `action=tools, tool=<工具名>` 按需读取完整输入 schema，最后以 `action=call` 调用。普通 Go 客户端仅使用截图和坐标输入，不链接 Cua SDK，也不声明 `desktop.nativeCua`。
- 原生 CUA 桥接会跨单次工具调用错误保留同一桌面会话；`set_agent_cursor_enabled` / `set_agent_cursor_motion` 只有在同会话状态读回匹配后才返回成功，等待超过 5 秒会作为调用错误返回。macOS GPU 客户端在进程主线程运行 AppKit cursor overlay loop，Tokio 客户端运行在后台线程。
- Rust 客户端在 Linux 上直接调用 `renameat2` 系统调用，兼容 CentOS 7 的旧 glibc；重命名不会覆盖已存在的目标，不支持该系统调用的内核会返回错误而非降级为非原子操作。

## Go 客户端桌面编码

默认 Go 客户端通过 BSD-2-Clause 的 `go.264` 提供 H.264 Baseline/AVCC，
并保留 MJPEG 通用回退；项目将上游模块替换为
[go.mod](../go.mod) 中指定的 `github.com/icepie/go.264` 维护分支。Linux amd64/arm64
按 NVENC、VA-API、CPU 顺序自动选择，Windows 使用 Media Foundation 后回退 CPU，
macOS amd64/arm64 使用系统 VideoToolbox 硬件 H.264 后回退 CPU。桌面状态栏会明确显示
“硬件加速”或“软件编码”及实际编码后端；新会话自动模式默认 30 FPS、画质 75。
全部路径仍为 `CGO_ENABLED=0`，不启动 FFmpeg 等外部进程。Linux 硬件后端通过系统
动态加载器访问驱动。需要兼容 musl 或 scratch 的静态客户端时，使用
`CGO_ENABLED=0 GO264_TAGS='-tags go264_nohwaccel' make client`。

未采用 `github.com/Eyevinn/hi264` 作为远程桌面编码器：该库面向 H.264
位流处理和测试图生成，只支持 16×16/8×8 平色块的 I_16x16 图像及 P_Skip，
不接收任意像素执行通用视频编码或运动估计；直接用于桌面会导致文字不可读并在
动态画面产生不可接受的全 IDR 开销。
