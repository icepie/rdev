# RDev NX 集成定稿

## 产品与传输

| 功能 | 定稿 |
| --- | --- |
| 桌面入口 | 从 RDev 设备列表或 `/remote-desktop?device=<id>` 打开。RDev 服务端提供并鉴权 NX 查看器，浏览器继续使用现有设备访问入口。 |
| 原生桌面 | Linux 支持 X11 和 Wayland，macOS 和 Windows 使用各自的原生宿主。查看器使用 NX 的全屏、音视频、键鼠和剪贴板。NX 移除旧 RDev 桌面查看器回退和局域网唤醒入口。Go、Rust 客户端继续提供各自的桌面能力。 |
| 浏览器 ↔ 设备 | 通过 WebRTC 发送音视频和桌面输入，跨网时支持 TURN。浏览器通过 RDev 服务端访问桌面信令。 |
| 设备 ↔ 服务端 | 控制连接负责注册和重连。原生桌面反向隧道和 Native I/O 支持经过设备身份认证的 QUIC。对应路径可按现有实现回退到 WebSocket。 |
| 文件和终端 | 沿用 RDev Web 文件管理、终端及 SSH 入口。沿用 RDev 消息和会话语义，通过 NX Native I/O 的 QUIC 流传输。文件列表、写入、续传和下载以及 PTY 输入、输出、窗口大小和退出状态都应可用。 |
| 设备监控 | 沿用 RDev 遥测采集器、监控面板及订阅和检查协议。硬件画像、系统指标、进程列表及详情走 Native I/O，字段按平台和设备能力上报。 |
| 命名与身份 | 产品名为 NX，注册版本为 `nx/<版本>`。运行产物用 `rdev-client-nx` 系列名称。默认设备 ID 使用 RDev 的持久化 `rdev-<12位十六进制字符>` 规则，保留 `deviceIdentity` 和 `reconnectProof`。已通过 `--id` 或 `RDEV_ID` 设置的设备 ID 是现有记录和访问地址的一部分。 |

## 代码职责

| 路径 | 职责 |
| --- | --- |
| [Linux](linux/src) | `main.c` 启动宿主，`tr_rdev.c` 负责 RDev 接入。`capture/`、`input/` 和 `x11/` 实现采集和输入，`host/` 提供本机桌面 API。 |
| [macOS](macos) | `rdev_nx/RdevNx.swift` 负责 RDev 接入，`Sources/TailRemote/` 提供原生屏幕、音频和输入宿主。 |
| [Windows](windows) | `rdev_nx/rdev_nx.cpp` 负责 RDev 接入，`host/nx_host/` 提供交互式桌面宿主入口并复用 `host/` 的采集、输入和音频模块。 |
| [NX viewer](web) 和 [RDev Desktop.tsx](../../web/ui/pages/Desktop.tsx) | RDev 根据 `nativeDesktop.supported` 进入 NX 查看器。查看器自身负责 WebRTC 会话、播放、全屏和输入。 |
| [RDev 服务端](../../internal/server) | `native_desktop.go` 负责查看器路由和鉴权，`native_desktop_viewer.go` 提供内嵌资产，`native_desktop_proxy.go` 转发宿主 API 和 WebSocket，`native_desktop_tunnel.go` 管理桌面隧道，`native_desktop_ice.go` 提供浏览器 ICE 配置。 |
| [QUIC 桥接](quic)、[传输](../../internal/transport) 和 [服务端](../../internal/server) | C、C++、Swift 通过桥接共用 RDev Go QUIC 实现。服务端 `native_quic.go` 接入已注册设备并分派桌面隧道与 `native_io.go`。 |
| [RDev 协议](../../internal/protocol)、[设备身份](../../internal/deviceidentity) 和 [遥测](../../internal/telemetry) | 共用设备注册、凭据、会话消息和监控采集逻辑。 |

## 构建与发布

Linux 在仓库根目录构建。启用 X11 需要安装 CMake 探测的 X11、Xext、Xtst、Xrandr、Xfixes 和 Xdamage 开发包。Wayland 及其媒体依赖可参照 NX 发布工作流。

```bash
cmake -S clients/rdev-native/linux -B build/nx-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/nx-linux --target rdev-client-nx
build/nx-linux/rdev-client-nx --server wss://rdev.example.com
```

macOS 和 Windows 的适配器及桌面宿主构建分别见 [macOS](macos/rdev_nx/README.md) 和 [Windows](windows/rdev_nx/README.md)。服务端 QUIC 与 TURN 的配置见 [部署文档](../../docs/deployment.md#nx-桌面与-quic)。

签名的适配器发布资产使用现有的 `rdev-native-linux-amd64`、`rdev-native-windows-amd64.exe`、`rdev-native-darwin-arm64` 命名，自动更新按资产名查找对应平台的文件及 `.sig`。发布后的文件直接从解压目录运行，不注册系统服务。macOS 的 `build.sh` 另外输出 `.build/nx-host`，Windows 输出 `rdev-client-nx-host.exe`。[NX 发布工作流](../../.github/workflows/native-client-release.yml)

## 发布验收

| 范围 | 验收条件 |
| --- | --- |
| Linux X11、Linux Wayland、macOS、Windows | 从统一入口登录，选择显示器，验证画面、系统音频、全屏、键鼠和剪贴板。音频需具备对应平台的可采集音源，Windows 检查默认播放端点。 |
| 公网桌面 | WebRTC 直连可用时能打开桌面。需要中继的网络中验证 TURN 下的音视频和输入。通过设备鉴权后才能获取 ICE 配置及短时凭据。 |
| QUIC | 面板确认 `nativeTransport` 与 `nativeIOTransport` 均报告 `quic`，实测 PTY、文件上传下载和监控，覆盖断线重连及允许的 WebSocket 回退。 |
| 身份与能力 | 重启同一配置后，确认设备 ID 与访问地址稳定。验证实时监控和进程查询，按平台核对硬件字段。 |
| 发布 | 核对 `nx/<版本>` 和运行产物名称，验证对应平台适配器和宿主组合。确认查看器入口和直接运行文件的品牌及签名更新。 |

之前的线上检查观察到 Zen 的 X11 画面和音频、macOS 的画面和音频，以及 Windows 的画面。Windows 在该环境下缺默认播放端点。四种桌面环境的完整真机矩阵按上表验收。

## 上游来源

宿主与查看器起源于 `f35f2523b973c085f096e1505306072e11428e99`。X11 适配来自上游议题中的 `gooob5/tailremote`，原始提交为 `99f035b`。上游与第三方版权信息见许可证。[上游仓库](https://github.com/LewisOrton/tailremote) · [X11 议题](https://github.com/LewisOrton/tailremote/issues/169) · [移植来源](https://github.com/gooob5/tailremote/tree/71703160a9ce21c2f13294ca4739c13bb0eb9486) · [LICENSE](LICENSE) · [第三方许可证](THIRD_PARTY_LICENSES.md)
