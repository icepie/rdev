# 参与 RDev 开发

[项目首页](README.md) · [文档中心](docs/README.md) · [构建工作流](.github/workflows/build.yml)

## 报告问题

先搜索[现有问题](https://github.com/icepie/rdev/issues)。复现时记录服务端与客户端的 `--version`、操作系统、CPU 架构、客户端类型和连接协议。对于界面问题，补充浏览器版本、窗口宽度和操作步骤。说明预期行为、实际结果及最小复现方式。

公开日志或截图前，去除管理令牌、设备密码、身份文件、真实域名、IP 地址及私人文件内容。涉及安全漏洞时，优先使用仓库提供的私密报告渠道，避免在公开 Issue 里披露可利用的细节。

## 构建与测试

默认开发流程需要 [Go](go.mod) 1.27.3 或兼容的更新版本、[Bun](package.json) 1.3.14、Node.js 和 Make。以下命令在仓库根目录执行。Go 服务端将 Web 静态文件嵌入二进制，首次构建需要先生成这些文件。

```bash
CGO_ENABLED=0 make build
./rdev-server --version
./rdev-client --version
```

`make build` 使用 `bun install --frozen-lockfile`，再运行 Vite 和 Go 编译器。按下方的本机试用步骤启动这两个程序。只构建 Go 客户端可用 `make client`，无图形界面构建可用 `make client-nogui`。

### 本机试用

在同一台 Linux 或 macOS 电脑上打开两个 Bash 窗口，进入存放二进制文件的目录。示例只监听本机，关闭自动更新，并将试用数据放在 `~/.rdev-demo`。

从 [Releases](https://github.com/icepie/rdev/releases) 选择同时含有服务端和 Go 客户端的版本。以 Linux x86-64 为例，下载 `rdev-server-linux-amd64` 和 `rdev-client-linux-amd64`，分别重命名为 `rdev-server` 和 `rdev-client`。也可以在源码根目录运行 [`make build`](#构建与测试)。

#### 1. 启动服务端

```bash
chmod +x rdev-server rdev-client
./rdev-server --data "$HOME/.rdev-demo/server" --no-auto-update \
  --http 127.0.0.1:19090 --ssh 127.0.0.1:19222 --tcp "" --kcp ""
```

打开 [本机仪表盘](http://127.0.0.1:19090)，输入终端打印的管理员令牌。首次启动时设备列表为空。未指定固定令牌时，每次启动都会生成新令牌。

#### 2. 接入第一台设备

在第二个窗口输入非空的试用密码。客户端以当前用户的权限运行，启动信息可能包含连接凭据，请妥善保管。

```bash
read -rsp '设备密码: ' device_password
echo
RDEV_IDENTITY_DIR="$HOME/.rdev-demo/client" ./rdev-client \
  --server ws://127.0.0.1:19090 --id build-01 --display-name 构建节点 \
  --password "${device_password:?请设置非空密码}" --no-gui --no-auto-update
```

#### 3. 验证连接

仪表盘出现 **构建节点** 后，点击该行的终端图标，运行 `pwd`。也可以在另一个终端使用 OpenSSH，[核对服务端主机密钥](docs/deployment.md#访问控制)后输入刚才的设备密码。

```bash
ssh -p 19222 build-01@127.0.0.1 'echo rdev-ok'
```

看到 `rdev-ok` 即表示命令已在设备上执行。SSH 用户名使用仪表盘显示的实际设备 ID。结束试用时，依次在客户端和服务端窗口按 Ctrl+C。

### 按修改范围验证

| 修改内容 | 建议检查 |
| --- | --- |
| Web UI | `bun install --frozen-lockfile`、`bun run typecheck`、`bun run test:web`、`bun run build` |
| Go | 干净目录使用 `make test`、`make vet`。静态文件已生成且前端未变时，可直接运行 `go test ./...`、`go vet ./...` |
| Linux / macOS 安装脚本 | `node --test scripts/test-runner-downloads.mjs` |
| Windows 安装脚本 | `pwsh -NoProfile -File scripts/test-runner-release.ps1` |
| Rust 客户端 | `make rust-client-rs-check`、`make rust-client-rs-smoke`，依赖见 [Rust README](clients/rdev-client-rs/README.md) |
| 文档 | 检查相对路径、锚点、命令参数和截图，说明需要特定系统或硬件的步骤 |

Vite 在构建时清空并重新生成 `internal/server/static/`。请等待它完成，再执行依赖嵌入资源的 Go 编译、测试或静态检查。涉及并发的变更，可参照 CI 对相关包运行 `go test -race`，需要支持 race 的工具链和 C 编译器。

## 代码导航

| 路径 | 职责 |
| --- | --- |
| [cmd](cmd/) | 服务端、Go 客户端和 Windows 服务包装器入口 |
| [internal/server](internal/server/) · [internal/client](internal/client/) | 服务端会话路由和设备侧操作 |
| [internal/protocol](internal/protocol/) · [internal/transport](internal/transport/) | 消息结构、传输帧和兼容性测试，参见[协议规范](docs/protocol-framing.md) |
| [web/ui](web/ui/) · [web/public](web/public/) | Web 应用、主题、翻译、安装脚本源文件 |
| [clients](clients/) | Rust 客户端与 Android APK |
| [scripts/ci](scripts/ci/) · [.github/workflows](.github/workflows/) | 交叉编译、测试和发布 |

## 提交变更

保持 PR 聚焦于一个问题。说明动机、用户可见行为、测试命令与结果，关联已有 Issue。修改协议时说明旧客户端与新服务端的兼容性，修改 UI 时附上相关视口的脱敏截图。Go 代码使用 `gofmt`，前端遵循 [UI 规范](docs/ui-style-guide.md)。

## Web 前端

Web UI 是 React 19 + Tailwind CSS v4 + Radix UI 单页应用，组件/设计令牌来自 [bb](https://github.com/get-bb/bb)（MIT）：

- 源码 `web/ui/`（页面 `pages/`、bb 组件 `components/`、主题令牌 `styles/app.css`、i18n `lib/dictionaries.ts` 中英双语），入口 `web/app.html`。
- 路由保持原有 URL：`/`、`/terminal`、`/remote-desktop`、`/batch`、`/sessions`、`/files`、`/monitor`、`/tasks`、`/browser`、`/agent`；`?token=` 管理令牌与 `rdev.devicePassword.<id>` 设备密码 localStorage 契约不变。
- 明暗主题：支持自动、浅色和深色，持久化在 `rdevTheme`，自动模式跟随系统。
- 构建顺序：`bun run build`（vite → `internal/server/static/`，go:embed）必须在 `go build` 之前。`internal/server/static/` 是被 `.gitignore` 忽略的生成目录，不能作为源码手工编辑；安装器源文件只维护在 `web/public/`，构建会同步 `run.sh`、`run.ps1` 和 `mustreademe.md`。
- 构建时生成 Brotli/gzip 静态资源；服务端按 `Accept-Encoding` 协商并设置 `Vary`，不在请求中压缩。带构建哈希的资源缓存一年且 `immutable`；HTML、安装脚本和缺失资源不使用不可变缓存。
- 生成 gzip 副本后构建会删除对应的原始文件，Go 只嵌入压缩副本；不带 `Accept-Encoding` 的请求由服务端解压回原文，全平台均不使用 UPX（UPX 改写可执行文件会破坏签名/解释器/加固兼容性）。Go 构建统一使用 `-trimpath -buildvcs=false -gcflags="all=-l" -ldflags "-s -w -buildid="`。
- Dashboard 不再预加载 Markdown 渲染器及完整扩展图标集；进入相关功能时才加载。
- HTTP 请求头超时 5 秒、keep-alive 空闲超时 60 秒；不设置整次请求的读写时限，以保留长时间文件传输、SSE 和 WebSocket。

### 响应式与连接状态

- 页面按路由加载；Dashboard 不预加载 Agent、终端和桌面的重型模块。
- 移动端沿用 BB 的响应式组件和触屏尺寸：导航抽屉支持 Escape 关闭与焦点恢复，窄屏触屏页头图标按钮为 36px、Agent 输入区操作为 40px；桌面保留紧凑密度。文件表格、批量输出和桌面设置在各自区域滚动，终端和 Agent 保留分屏。
- Agent 侧栏以 768px 为断点（不依赖鼠标或触屏）：固定保留 48px 导航轨，默认会话栏 312px；窄屏使用 `min(100vw - 48px, 312px)` 揭开式侧栏，对话区保持宽度整体平移；右侧面板使用全宽滑入布局。移动侧栏默认收起，展开状态不覆盖桌面偏好；横屏短高度时侧栏整体可滚动，导航和底部信息仍可到达。
- Agent 停止请求等待回执期间不可重复提交；重置清空队列、待办和运行状态。明确的连接前配置错误停止自动重连，修正配置后可手动重连；普通网络中断仍自动重试。
- 批量命令与文件分发同一时间只运行一个操作，连接中断会结束未完成的结果并恢复操作按钮；文件工作区选择文件后可预览或下载。

## 队列、背压与流转发语义

所有设备侧共享连接都遵循同一原则：**慢消费者只影响自己，绝不拖住设备读循环，也绝不静默丢字节**。

- 设备读循环只负责入队；每个浏览器 WebSocket（文件、GPU 子流）和每个会话输入各有一个写协程与有界队列（文件 256 帧 / 8 MiB，GPU 子流 8 MiB，会话 stdin 1 MiB）。
- 文件与 GPU 的浏览器 WebSocket 写入带 10 秒截止时间。队列满或写超时：文件连接按既有清理流程回收该连接的全部路由；GPU 隧道只结束该子流并向设备发 Close 帧，同设备其它子流继续；会话 stdin 队列溢出或写入失败会结束该会话并通知服务端。
- 端口转发（`-L`/`-R`）的写队列满即关闭该转发，不再“等 30 秒后丢一帧继续”——旧的丢帧行为会让字节流看似正常但内容截断。
- Web Terminal 正常结束（设备给出退出码）时先排空 stdout/stderr 再发 `exit`；取消结束立即发 `exit -1`，不等待退出码。并发关闭与写入由 `go test -race` 覆盖。

## 跨平台构建与发布

```bash
# Go 交叉编译
make cross

# Linux ARM64 客户端
CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -o rdev-client-arm64 ./cmd/rdev-client

# Win7 兼容构建，需要 XTLS go-win7 工具链
GO_WIN7=/path/to/go-win7/bin/go make win7-go-client win7-service-wrapper

# 可选的 Rust 桌面构建
make rust-client-rs
make rust-client-rs-win7-package
```

发布标签前应通过 Rust 的格式检查、Clippy、单元测试及 `make rust-client-rs-smoke`；GPU 发布流程要求这些检查和跨平台构建、Windows 包启动检查全部成功。文件传输冒烟使用必需的 SHA-256 上传摘要，并核对上传完成及下载元数据中的摘要。已发布标签不重写；发布检查修复使用新的补丁版本。

macOS 产物在标签构建中必须带操作系统签名（Developer ID + 公证），签名凭据与 `nicecode-tools` 共用，失败即阻断发布；全平台产物均不再做 UPX 压缩，统一靠编译与链接参数减小体积。Windows Authenticode 签名默认跳过，如需开启可设置仓库变量 `ENABLE_WINDOWS_SIGNING=true`（全平台 `.sig` 升级包签名不受影响）。细节见 [docs/release-signing.md](docs/release-signing.md)。
