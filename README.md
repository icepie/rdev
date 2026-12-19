# RDev

[![Build](https://github.com/icepie/rdev/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/icepie/rdev/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/icepie/rdev?label=release)](https://github.com/icepie/rdev/releases)
[![Go](https://img.shields.io/github/go-mod/go-version/icepie/rdev)](go.mod)

**通过 SSH 和浏览器调试远程设备。** 设备主动连接你部署的 RDev 服务端。即使设备在 NAT 后面、没有公网地址，也能用设备 ID 登录 Shell、传文件、转发端口，或从浏览器查看主机负载和远程桌面。

[快速开始](#快速开始) · [下载发行版](https://github.com/icepie/rdev/releases) · [部署指南](docs/deployment.md) · [文档中心](docs/README.md) · [参与开发](CONTRIBUTING.md)

![RDev 深色监控页，左侧切换设备，右侧查看 CPU、内存、磁盘和网络的两分钟趋势](docs/images/monitor.png)

*本地运行的 RDev Web UI，设备和指标为示例数据。更多截图见[操作指南](docs/workflows.md)，包括[远程桌面](docs/workflows.md#远程桌面)和 [Agent 操作](docs/workflows.md#使用-agent-读取构建报告)。*

## 快速开始

在同一台 Linux 或 macOS 电脑上打开两个 Bash 窗口，进入存放二进制文件的目录。示例只监听本机，关闭自动更新，并将试用数据放在 `~/.rdev-demo`。

从 [Releases](https://github.com/icepie/rdev/releases) 选择同时含有服务端和 Go 客户端的版本。以 Linux x86-64 为例，下载 `rdev-server-linux-amd64` 和 `rdev-client-linux-amd64`，分别重命名为 `rdev-server` 和 `rdev-client`。也可以在源码根目录运行 [`make build`](CONTRIBUTING.md#构建与测试)。

### 1. 启动服务端

```bash
chmod +x rdev-server rdev-client
./rdev-server --data "$HOME/.rdev-demo/server" --no-auto-update \
  --http 127.0.0.1:19090 --ssh 127.0.0.1:19222 --tcp "" --kcp ""
```

打开 [本机仪表盘](http://127.0.0.1:19090)，输入终端打印的管理员令牌。首次启动时设备列表为空。未指定固定令牌时，每次启动都会生成新令牌。

### 2. 接入第一台设备

在第二个窗口输入非空的试用密码。客户端以当前用户的权限运行，启动信息可能包含连接凭据，请妥善保管。

```bash
read -rsp '设备密码: ' device_password
echo
RDEV_IDENTITY_DIR="$HOME/.rdev-demo/client" ./rdev-client \
  --server ws://127.0.0.1:19090 --id build-01 --display-name 构建节点 \
  --password "${device_password:?请设置非空密码}" --no-gui --no-auto-update
```

### 3. 验证连接

仪表盘出现 **构建节点** 后，点击该行的终端图标，运行 `pwd`。也可以在另一个终端使用 OpenSSH，[核对服务端主机密钥](docs/deployment.md#访问控制)后输入刚才的设备密码。

```bash
ssh -p 19222 build-01@127.0.0.1 'echo rdev-ok'
```

看到 `rdev-ok` 即表示命令已在设备上执行。SSH 用户名使用仪表盘显示的实际设备 ID。结束试用时，依次在客户端和服务端窗口按 Ctrl+C。

> [!IMPORTANT]
> 管理员令牌可以访问设备终端和文件。设备密码为空时，SSH 允许开放访问。跨主机部署前，请配置 HTTPS/WSS、限制注册入口并保护数据目录。详见[部署与访问控制](docs/deployment.md)。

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
