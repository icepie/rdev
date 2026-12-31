# RDev 文档

[项目首页](../README.md) · [下载发行版](https://github.com/icepie/rdev/releases) · [贡献指南](../CONTRIBUTING.md)

## 第一次使用

1. [部署服务端](deployment.md)，配置 HTTPS/WSS 和访问权限。容器部署见 [Docker Compose](deployment.md#docker-compose)。
2. 部署完成后，打开面板并按设备系统接入客户端。[快速开始](../README.md#快速开始)
3. 查看监控、连接远程桌面、打开终端或浏览 Agent 工具调用。[图文操作指南](workflows.md)

需要手动安装或先在本机验证时，参见[客户端安装指南](clients.md)和[本机试用](../CONTRIBUTING.md#本机试用)。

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
- **发布** [发布签名](release-signing.md) · [版本说明归档](releases/) · [历次验证记录](verification/) · [历史审计与调研归档](archive/)

归档记录描述特定版本的行为。排查当前版本时，请先查看相应指南及所安装二进制的 `--help`。
