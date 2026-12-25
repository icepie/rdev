# 部署与访问控制

[文档中心](README.md) · [同机试用](../CONTRIBUTING.md#本机试用) · [客户端安装与升级](clients.md) · [故障排查](#故障排查)

先确定设备如何连接服务端，以及谁能访问管理界面。设备处于内网时，只要能向服务端发起连接即可。调试电脑用 SSH 或浏览器连接服务端。

## 端口规划

| 服务端参数 | 原生默认值 | 用途 | 仓库 Compose 默认映射 |
| --- | --- | --- | --- |
| `--http` | `:8080` | Web UI、API、WebSocket 设备连接和安装脚本 | TCP 8080 |
| `--ssh` | `:2222` | SSH、SCP、SFTP、rsync 和端口转发 | TCP 2222 |
| `--tcp` | `:8081` | 客户端原生 TCP 连接 | 无 |
| `--kcp` | `:8082` | 客户端 KCP 连接 | 无 |
| `--airhand-quic` | `:4433` | NX 桌面隧道和 Native I/O 等 QUIC 流量（UDP） | UDP 4433 |
| `--proxy` | 关闭 | HTTP/SOCKS5 代理 | 无 |

原生默认地址会监听所有接口。仅用 WebSocket 接入时，可以用 `--tcp "" --kcp ""` 关闭另外两个入口。设备连接的 TCP 端口与调试者登录的 SSH 端口用途不同。

## 原生服务端

以下示例假设反向代理和 RDev 在同一台主机，代理提供有效的 TLS 证书。将 `rdev.example.com` 替换为实际域名。在首次启动前限制网络来源，因为首次设备注册开放。通过服务管理器为服务端注入固定的 `RDEV_ADMIN_TOKEN`。

```bash
./rdev-server --data "$HOME/.rdev" --no-auto-update \
  --http 127.0.0.1:8080 --ssh 127.0.0.1:2222 --tcp "" --kcp "" \
  --public-server wss://rdev.example.com \
  --tunnel-base wss://rdev.example.com
```

- 将域名根路径转发到 `127.0.0.1:8080`，保留 WebSocket Upgrade、长连接和 SSE 流式响应。浏览器使用 `https://rdev.example.com`，设备使用 `wss://rdev.example.com`。避免在访问日志中记录带令牌的查询参数。
- `--public-server`（`RDEV_PUBLIC_SERVER`）指定安装脚本使用的地址，覆盖请求 Host 推导结果。`--tunnel-base`（`RDEV_TUNNEL_BASE`）指定 TCP 隧道回拨入口，主要用于原生 TCP/KCP 接入的设备。通过 WebSocket 注册的设备复用主连接入口。
- 示例的 SSH 端口仅本机可达。需要从调试电脑直连时，将 `--ssh` 绑定到可信网络接口，并限制可访问的来源。HTTP 反向代理只处理 Web 流量。

## NX 桌面与 QUIC

NX 客户端通过 WSS 注册并获取 QUIC 端点的证书指纹。QUIC 默认连接 WSS 域名的 UDP 4433。服务端通过 `--airhand-quic` 或 `RDEV_AIRHAND_QUIC_ADDR` 设置监听地址。跨公网时需要放行云防火墙和主机防火墙，容器部署还需要映射 UDP 端口。如果 QUIC 与 WSS 使用不同地址或端口，在客户端设置 `RDEV_NX_QUIC_HOST` 和 `RDEV_NX_QUIC_PORT`。

浏览器通过 RDev 网页加载 NX 查看器，使用 WebRTC 连接设备。需要 TURN 时，在服务端设置以下变量。

| 变量 | 用途 |
| --- | --- |
| `RDEV_NX_TURN_URL` | 通用 TURN 地址，追加到默认 ICE 配置 |
| `RDEV_NX_TURN_SHARED_SECRET` | 通用 TURN 的共享密钥 |
| `RDEV_NX_DEVICE_TURN_URLS` | 设备 ID 到 TURN 地址的 JSON 对象。匹配的设备只使用指定的中继 |
| `RDEV_NX_DEVICE_TURN_SHARED_SECRET` | 设备级 TURN 的共享密钥，设置设备映射时必填 |

服务端在完成设备鉴权后提供 ICE 配置。生成的 TURN 凭据有效期为 10 分钟。

## Docker Compose

从仓库根目录运行。下面的端口变量将映射限制在宿主机回环地址。请为后续 Compose 操作保留相同配置，可通过受保护的环境文件管理变量。

```bash
export RDEV_HTTP_PORT=127.0.0.1:8080
export RDEV_SSH_PORT=127.0.0.1:2222
docker compose up -d
docker compose ps
curl -fsS http://127.0.0.1:8080/healthz
```

[Compose 配置](../docker-compose.yml)默认使用 `ghcr.io/icepie/rdev-server:latest`。通过 `RDEV_IMAGE_TAG` 固定镜像标签。容器通过 `rdev-data` 卷持久化 `/data`，已关闭内置自动更新。用 `docker compose pull` 和 `docker compose up -d` 更新，保留数据卷。通过 `ws://127.0.0.1:8080` 在宿主机上接入测试设备。跨主机时按上文配置 WSS，并在 Compose 的 `command` 中添加 `--public-server` 和 `--tunnel-base`。容器内的 HTTP 和 SSH 服务仍需监听容器网络接口。

## 访问控制

| 凭据 | 使用位置 | 授权范围 |
| --- | --- | --- |
| 管理员令牌 | `RDEV_ADMIN_TOKEN` 或 `--admin-token` | Web UI 和管理 API，可直接使用设备终端、文件等能力 |
| 设备密码 | 客户端 `--password` | 指定设备的 SSH 登录及代理认证等。留空会开放该设备的 SSH 访问 |
| SSH 公钥 | 服务端 `<data>/authorized_keys` | 受信任的公钥可登录该服务端下的所有在线设备 |
| 重连凭证 | 客户端身份文件 | 恢复已注册身份，保留设备名称归属 |

未提供管理员令牌时，`rdev-server` 会为本次运行随机生成并打印一个令牌。容器部署可在受控终端查看 `docker compose logs rdev-server`。重启后需要使用新令牌。管理令牌可以代替设备密码进入 Web 工作区，请按管理权限保管。

管理员令牌不限制设备的首次注册。未占用的名称可被先注册的身份取得。请用防火墙、私有网络或反向代理限制入口。跨不可信网络使用 WSS 或受保护的加密通道，原生 TCP、KCP、明文 WS 会传输重连凭证。

使用 SSH 公钥时，将调试者的**公钥**单独一行追加到服务端数据目录下的 `authorized_keys`。首次登录前，可在服务端核对 SSH 主机密钥指纹。以下路径对应[同机试用](../CONTRIBUTING.md#本机试用)。

```bash
ssh-keygen -lf "$HOME/.rdev-demo/server/host_key"
```

## 设备身份与撤销

首次注册前，Go、Rust 和 Android 客户端会在本地保存随机身份 `deviceIdentity` 和独立的重连凭证 `reconnectProof`。两者各为 64 位小写十六进制字符串。服务端保存 proof 的 SHA-256 校验值。公开的设备 ID 和进程实例标识 `instanceId` 无法用于证明身份。

### 名称和重连

- 同一有效身份重连时会恢复原设备 ID，替换旧连接。不同身份申请已占用的名称时会得到带后缀的 ID。已撤销的名称也会保留。
- Go 和 Rust 客户端省略 `--id` 和 `RDEV_ID` 时，会在首次启动时生成 `rdev-` 加 12 位十六进制字符的短 ID。旧版本使用主机名的设备升级时，显式传入原 ID 并保留身份目录，以延续原有历史。
- 显示名可随时更改，SSH 用户名和历史归属保持稳定。Go 和 Rust 默认显示主机名，支持 `--display-name` 和 `RDEV_DISPLAY_NAME`，命令行优先。Android 默认显示设备名或机型，连接链接支持 `displayName`（别名 `name`）。

### 备份与迁移

| 系统 | 身份文件默认位置 |
| --- | --- |
| Linux | `$XDG_CONFIG_HOME/rdev` 或 `~/.config/rdev` |
| macOS | `~/Library/Application Support/rdev` |
| Windows | `%APPDATA%/rdev` |
| Android APK | 应用私有 SharedPreferences |

Go 和 Rust 客户端按服务端入口和配置 ID 隔离 `identity-*.json`，可用 `RDEV_IDENTITY_DIR` 指定目录。客户端通过原子写入保护身份文件，保存失败或文件损坏时会拒绝启动。恢复时使用原文件。删除后重新注册会失去原身份，两个实例共用一份凭证则会相互替换。

备份服务端数据目录（默认 `~/.rdev`）时，一并保护主机私钥、授权公钥列表、`identity-registry.json`、定时任务和会话历史。丢失注册表也会丢失撤销记录。

### 管理 API

以下请求均需管理员令牌。使用 `GET /api/identity` 查询身份和审计记录，响应中不包含重连 proof。

| 操作 | 请求 | JSON 字段与影响 |
| --- | --- | --- |
| 在线更新 | `POST /api/clients/update` | `device`、可选 `target`。向支持自更新的在线设备发送签名更新请求，并等待结果 |
| 改名或改 ID | `POST /api/identity/rename` | `deviceIdentity` 加 `newClientId`、`newDisplayName` 中至少一项。设置后的显示名称由服务端保留，设备断开后可按新配置重连 |
| 临时下线 | `POST /api/identity/offline` | `deviceIdentity`。断开当前连接，保留身份和后续重连权限 |
| 永久撤销 | `POST /api/identity/revoke` | `deviceIdentity`。断开控制连接和桌面隧道，并拒绝该身份后续重连 |

新 ID 应符合 `[A-Za-z0-9._-]{1,64}` 且未被占用。以下示例会更改设备 ID，请先核对身份。

```bash
curl -fsS -H "X-RDev-Token: $RDEV_ADMIN_TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"deviceIdentity":"<替换为目标设备身份>","newClientId":"rdev-office"}' \
  https://rdev.example.com/api/identity/rename
```

改显示名称时使用 `newDisplayName`，改 ID 时使用 `newClientId`，也可以在同一请求中同时设置。在线设备会断开并按服务端保存的新设置重连。临时下线不会撤销设备身份。

存储故障时服务端拒绝新身份注册。撤销写盘失败时，服务端仍会断开当前设备并返回错误。修复存储后需重新查询撤销状态。

## 运行健康与指标

服务端通过 `GET /healthz` 提供不带运行信息的公开存活检查；`GET /readyz`、`GET /api/health`、`GET /metrics` 使用管理 API 鉴权（`X-RDev-Token`）。已知历史/身份/定时任务存储故障或调度器停止时，readiness 返回 503，存活检查仍返回 200。

指标采用 Prometheus 文本格式；失败计数仅分 device/transport，进程重启后归零。健康查询不启动懒加载子系统、不扫描磁盘；正常状态仅代表已初始化子系统和已访问历史没有已知故障，不是全盘完整性保证。历史故障应通过 Agent 的显式恢复操作保留原件后恢复；调度器存储故障需先修复存储再重启，不能删除 manifest 绕过。

下面的命令在原生部署的服务端执行，调用终端需已设置同一个 `RDEV_ADMIN_TOKEN`。同机试用时将端口换成 `19090`。

```bash
curl -fsS http://127.0.0.1:8080/healthz
curl -fsS -H "X-RDev-Token: $RDEV_ADMIN_TOKEN" http://127.0.0.1:8080/readyz
curl -fsS -H "X-RDev-Token: $RDEV_ADMIN_TOKEN" http://127.0.0.1:8080/metrics
```

## 可选网络功能

### WebRTC 直连

服务端添加 `--webrtc` 或设置 `RDEV_WEBRTC=true`。默认使用公共 STUN，需要自定义 ICE 服务时设置 `--webrtc-ice-servers` 或 `RDEV_WEBRTC_ICE_SERVERS`，传入 `[]` 可仅使用本机候选地址。

浏览器先通过服务端确认设备能力、鉴权并交换信令。旧客户端、未启用 WebRTC 或网络不允许直连时，继续使用服务端中继。

| 场景 | 所需能力 | 直连数据与回退行为 |
| --- | --- | --- |
| [桌面](remote-desktop.md) | `desktop.rtc` | 视频通过 `rdev-desktop` 传输。输入和剪贴板仍走服务端进行权限检查与 Agent 仲裁。直连失败时恢复 WebSocket 视频。 |
| [文件](file-workspace.md) | Go 或 Rust 的 `fileRTC` | 文件内容通过有序可靠的 `rdev-file` 传输。目录和传输控制留在服务端。断线后取消旧任务，从已确认的偏移量经中继续传。 |
| Web 终端 | Rust 的 `terminalRTC` | PTY 输入输出通过 `rdev-terminal` 传输。窗口尺寸和退出码经服务端。经设备确认后可切回同一个 PTY，恢复超时则断开。 |

终端回退时只发送尚未提交的输入，避免重复执行命令。在途字节可能丢失。进入会话监看后会恢复中继广播，直连期间的历史输出不保存在服务端。主控制连接断开会关闭对应 PTY 和直连资源。

### HTTP 与 SOCKS5 代理

在服务端启动参数中添加 `--proxy 127.0.0.1:11080`，或设置 `RDEV_PROXY_ADDR`。同一端口识别两种协议，认证用户名决定哪台设备提供网络出口。仅向可信调用方开放。

两种协议都使用设备密码认证，支持以下方式。

- 组合式：用户名 `设备ID@设备密码`，密码任意值（首个 `@` 分割，设备 ID 本身不含 `@`）
- 标准式：用户名 `设备ID`，密码 `设备密码`
- 无密码设备：用户名必须是设备 ID，密码任意

使用标准格式时，让 curl 提示输入设备密码。下例从服务端本机发起请求。

```bash
curl --proxy http://127.0.0.1:11080 --proxy-user build-01 https://example.com
curl --proxy socks5h://127.0.0.1:11080 --proxy-user build-01 https://example.com
```

性能：每条代理连接由设备回拨一条专用 WebSocket 承载（原始字节透传，连接间完全并行）；旧版客户端自动回退到控制连接组帧路径，协议向后兼容。明文 HTTP 代理为每请求一连接（强制 `Connection: close`）；HTTPS 走 CONNECT 纯透传不受影响。

## 故障排查

| 现象 | 先检查什么 |
| --- | --- |
| 页面可打开，但没有设备 | 核对客户端启动输出中的地址与分配的 ID。Compose 默认接收 WS，原生 TCP 需要单独映射。反向代理须转发 WebSocket 升级请求。 |
| 重启后管理 API 返回 401 | 检查服务端是否使用随机令牌。用本次启动的令牌重新登录，并更新健康检查。 |
| SSH 登录失败 | 检查设备在线状态、实际 ID、SSH 端口、设备密码，以及公钥是否在服务端正确的数据目录中。 |
| 设备名多了后缀 | 确认服务端入口、配置 ID 和原身份文件是否一致。检查名称是否已被其他身份保留。 |
| 能打开终端，桌面显示不可用 | 检查图形会话、屏幕录制和输入权限，核对[平台支持表](remote-desktop.md#platform-backend-matrix)。 |
| 存活检查正常，就绪检查返回 503 | 通过 `/api/health` 定位存储或调度器故障，核对磁盘空间、目录权限和[恢复流程](scheduler.md)。 |
