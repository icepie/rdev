# RDev 文档

[项目首页](../README.md) · [下载发行版](https://github.com/icepie/rdev/releases) · [贡献指南](../CONTRIBUTING.md)

## 第一次使用

1. [在本机连接第一台设备](../README.md#快速开始)，确认 Web 终端和 SSH 能执行命令。
2. [部署服务端](deployment.md)，规划端口、HTTPS/WSS 和访问权限。已有容器环境可直接查看 [Docker Compose](deployment.md#docker-compose)。
3. [安装客户端](clients.md)，选择对应平台的二进制文件或安装脚本。
4. [跟着截图操作](workflows.md)，查看监控、打开终端、预览文件、连接远程桌面或查看 Agent 工具调用。

## 日常使用与维护

| 我想要… | 相关文档 |
| --- | --- |
| 找到负载异常的设备 | [查看设备负载](workflows.md#查看设备负载) · [指标刷新和性能](dashboard-telemetry.md) |
| 传文件或连接设备上的开发服务 | [SSH、SFTP 与端口转发](workflows.md#通过-ssh-连接) · [文件预览与传输](file-workspace.md) |
| 远程操作图形界面 | [桌面能力与平台支持](remote-desktop.md) · [WebRTC](deployment.md#webrtc-直连) · [服务端 Chrome](browser-cdp.md) |
| 使用模型或计划任务 | [配置模型](agent-configuration.md) · [Agent 工作区](agent-workspace.md) · [调度器](scheduler.md) |
| 迁移设备、授权或撤销 | [访问控制](deployment.md#访问控制) · [设备身份](deployment.md#设备身份与撤销) |
| 升级客户端、排查故障 | [自动更新与签名](clients.md#自动更新) · [运行健康与指标](deployment.md#运行健康与指标) · [常见问题](deployment.md#故障排查) |

## 平台与开发

- **平台** [Windows 服务和旧版本兼容](clients.md#windows-兼容性) · [Rust 客户端](../clients/rdev-client-rs/README.md) · [Android APK](android-apk.md) · [Termux](android-termux.md)
- **实现** [构建与测试](../CONTRIBUTING.md#构建与测试) · [协议帧与测试向量](protocol-framing.md) · [流转发和背压](../CONTRIBUTING.md#队列背压与流转发语义) · [UI 规范](ui-style-guide.md)
- **发布** [发布签名](release-signing.md) · [版本说明归档](releases/) · [历次验证记录](verification/)

归档记录描述特定版本的行为。排查当前版本时，请先查看相应指南及所安装二进制的 `--help`。
