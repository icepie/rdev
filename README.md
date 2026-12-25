# RDev

**一行命令接入设备，解锁远程操作。**

在浏览器里控制桌面、运行终端命令、传文件，或让 Agent 读取设备文件并协助排查。也可以用标准 SSH 工具连接。设备主动连接 RDev 服务端，位于 NAT 后也能接入。

为现代浏览器提供低延迟远程桌面。设备支持时可启用 H.264 硬件编码，网络允许时可通过 WebRTC 直传桌面视频。

NX 提供 Linux、macOS 和 Windows 的原生桌面，并通过 QUIC 接入 RDev 文件、终端和监控。[NX 集成定稿](clients/rdev-native/RDEV_INTEGRATION.md)

[![Build](https://github.com/icepie/rdev/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/icepie/rdev/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/icepie/rdev?label=release)](https://github.com/icepie/rdev/releases)
[![Go](https://img.shields.io/github/go-mod/go-version/icepie/rdev)](go.mod)

[快速开始](#快速开始) · [部署服务端](docs/deployment.md) · [下载发行版](https://github.com/icepie/rdev/releases) · [文档中心](docs/README.md) · [参与开发](CONTRIBUTING.md)

## 快速开始

**1. 打开面板。** 服务端部署好后，用管理员令牌登录自己的 RDev 面板，在首页找到「一键启动客户端」。

**2. 接入设备。** 在 Linux 或 macOS 设备的终端运行这一行。将示例域名改成你部署且信任的服务端。

```bash
curl -fsSL https://rdev.example.com/run.sh | sh -s -- --server wss://rdev.example.com --random-password
```

| 设备系统 | 从面板接入 |
| --- | --- |
| **Linux / macOS** | 也可以切到「Linux / macOS」，点击「复制（随机密码）」，在设备终端粘贴运行。 |
| **Windows** | 切到「Windows」，点击「复制（随机密码）」，在设备的 PowerShell 粘贴运行。 |
| **Android** | 切到「Android」，下载并安装 APK。打开 App，填入服务端的 WSS 地址、设备 ID 和访问密码，保存后点「启动在线」。按需授权录屏和触控。[Android 接入说明](docs/android-apk.md#run-steps) |

**3. 开始操作。** 等设备出现在面板上，点击该行的桌面、终端或文件图标。使用 SSH 时，用户名填设备 ID，密码用客户端设置或生成的设备密码。Agent 可在配置模型后从设备行打开。

[![在 RDev 浏览器远程桌面中操作 Linux 设备上的 Blender 地形场景](docs/images/remote-desktop.png)](docs/images/remote-desktop.png)

*本地示例设备上的 Blender 界面，经 RDev 远程桌面传到浏览器。*

[本机试用](CONTRIBUTING.md#本机试用) · [手动安装、Termux 和旧版 Windows](docs/clients.md)

## 界面一览

### 设备总览与文件预览

<a href="docs/images/dashboard.png"><img width="49%" alt="设备总览，按卡片查看不同平台的在线设备和资源用量" src="docs/images/dashboard.png"></a>
<a href="docs/images/files.png"><img width="49%" alt="文件工作区，目录树与 Markdown 预览并排显示" src="docs/images/files.png"></a>

### 设备监控与 Agent 工作区

<a href="docs/images/monitor.png"><img width="49%" alt="设备监控，展示 CPU、内存、磁盘 I/O 和网络流量曲线" src="docs/images/monitor.png"></a>
<a href="docs/images/agent-operation.png"><img width="49%" alt="Agent 工作区，工具结果与设备文件原文并排显示" src="docs/images/agent-operation.png"></a>

### 分屏终端

[![浏览器终端并排查看设备上的构建记录和服务状态](docs/images/terminal.png)](docs/images/terminal.png)

点击任意截图查看原图。各功能的操作步骤见[图文操作指南](docs/workflows.md)。

## 工作原理

```mermaid
flowchart LR
    device["设备上的 rdev-client"] -->|"主动连接 · WSS / TCP / KCP"| server["rdev-server"]
    ssh["OpenSSH / SFTP / rsync"] -->|"SSH · 设备 ID"| server
    browser["浏览器"] -->|"HTTPS / WebSocket"| server
    browser <-->|"可选 WebRTC 数据通道"| device
```

服务端按设备 ID 路由会话。设备侧只需能连接服务端，无需单独运行 SSH 服务。默认由服务端中继数据。启用 WebRTC 后，支持的客户端可直传桌面视频、文件或终端数据，鉴权和信令仍经过服务端。

## 按任务查找功能

| 任务 | 从哪里开始 |
| --- | --- |
| 排查构建变慢、磁盘占满 | [设备列表与主机监控](docs/workflows.md#查看设备负载) |
| 登录 Shell、复制文件、转发端口 | [SSH 与文件操作](docs/workflows.md#通过-ssh-连接) |
| 查看屏幕、控制鼠标和键盘 | [远程桌面操作](docs/workflows.md#远程桌面) · [平台支持](docs/remote-desktop.md) |
| 向多台设备分发文件、定时执行命令 | [批量操作与定时任务](docs/workflows.md#批量操作与定时任务) |
| 接入模型，使用设备工具和后台任务 | [Agent 操作示例](docs/workflows.md#使用-agent-读取构建报告) · [模型配置](docs/agent-configuration.md) |

## 选择客户端

| 客户端 | 适用场景 |
| --- | --- |
| **Go** · 默认 | Linux、macOS、Windows 的终端、文件、端口转发和远程桌面，支持 H.264 与 MJPEG 回退 |
| [Rust](clients/rdev-client-rs/README.md) · 实验性 | 需要 GPU 桌面隧道、原生 CUA 或 WebRTC 终端的场景，能力取决于构建选项 |
| [Android APK](docs/android-apk.md) | Android 7.0+ 屏幕共享与辅助功能输入 |
| [Termux](docs/android-termux.md) | 在 Android 上使用交互式 Shell、SSH 和文件工具 |

更多内容见[文档中心](docs/README.md)，包括 Docker Compose、Windows 服务、故障排查和协议说明。提交问题前，请查看[贡献指南](CONTRIBUTING.md)。
