# 从设备列表到远程操作

[文档中心](README.md) · [快速开始](../README.md#快速开始) · [排查连接问题](deployment.md#故障排查)

以下截图来自本地运行的 RDev。设备列表和性能曲线使用示例数据。远程桌面、终端与文件页连接本机 Go 客户端，使用示例地形项目和构建报告。以下命令使用本机试用的设备 ID 和端口。[本机试用](../CONTRIBUTING.md#本机试用)

## 查看设备负载

在首页按设备 ID、显示名或操作系统搜索，用右上方的按钮切换卡片和表格视图。下图中“构建节点”是显示名，连接时用下方的 `build-01`。点击设备卡片底部的图标即可打开终端、桌面、文件或 Agent。

![六台示例设备的卡片，显示各自的系统、资源用量、版本、连接状态和操作入口](images/dashboard.png)

进入监控页，选择左侧的设备，从 2 分钟、15 分钟、1 小时中选一个时间范围。例如构建变慢时，先对照 CPU 和磁盘 I/O 曲线，再打开终端确认进程。短时峰值在较长时间范围内可能不明显。详见[仪表盘数据更新机制](dashboard-telemetry.md)。

![构建节点的 CPU、内存、磁盘 I/O 和网络带宽趋势](images/monitor.png)

## 通过 SSH 连接

SSH 客户端连接的是 **RDev 服务端**，命令在 **设备端** 执行。将 `127.0.0.1` 和 `19222` 换成部署时的 SSH 地址和端口，原生服务端默认端口为 `2222`。

```bash
ssh -p 19222 build-01@127.0.0.1
ssh -p 19222 build-01@127.0.0.1 'pwd'
sftp -P 19222 build-01@127.0.0.1
scp -P 19222 ./report.txt build-01@127.0.0.1:/tmp/
rsync -az -e 'ssh -p 19222' ./reports/ build-01@127.0.0.1:/tmp/reports/
```

SCP 和 SFTP 的端口选项为大写 `-P`。示例中的目标路径适用于 Unix，rsync 要求两端都能执行 `rsync`。公钥登录的授权范围见[访问控制](deployment.md#访问控制)。

### 转发端口

假设设备有一个只监听本机 3000 端口的开发服务，在调试电脑上执行第一条命令后，打开 `http://127.0.0.1:13000` 即可访问。第二条命令让设备在本机 13001 端口监听，将收到的连接转发到调试电脑的 3000 端口。保持 SSH 会话运行，按 Ctrl+C 停止。

```bash
ssh -N -L 127.0.0.1:13000:127.0.0.1:3000 -p 19222 build-01@127.0.0.1
ssh -N -R 127.0.0.1:13001:127.0.0.1:3000 -p 19222 build-01@127.0.0.1
```

## 浏览器终端

打开 `/terminal?device=build-01`，确认标签上的设备 ID 后再执行命令。用「向右拆分」并排打开两个会话，一个查看构建记录，另一个检查服务状态。图中设备与服务端在同一台机器上，所以可以通过回环地址检查服务端。

![两个浏览器终端并排显示，左侧查看构建记录，右侧验证服务端返回 ok](images/terminal.png)

<details>
<summary>在终端中显示图片</summary>

Web Terminal 和 Sessions 支持 Sixel、iTerm2 inline image 与 Kitty graphics inline image，可用于 `yazi`、`chafa`、`img2sixel` 等工具的图片预览。Web Terminal 会设置：

```bash
echo "$TERM $COLORTERM $TERM_PROGRAM $RDEV_IMAGE_PROTOCOLS"
# xterm-256color truecolor RDev sixel,iterm2,kitty
```

可用以下命令快速测试：

```bash
# Sixel：推荐优先测试
chafa -f sixels image.png
img2sixel image.png

# iTerm2 inline image：无需额外工具，测试 1x1 PNG
printf '\033]1337;File=inline=1;width=10px;height=10px:%s\a\n' \
  'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/p9sAAAAASUVORK5CYII='

# Kitty graphics inline image：测试 1x1 PNG
printf '\033_Ga=T,f=100,s=10,v=10;%s\033\\\n' \
  'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/p9sAAAAASUVORK5CYII='
```

`yazi` 可配置为 `sixel`、`iterm2` 或 Kitty inline 预览协议。Kitty graphics 的远端文件路径/临时文件模式不会桥接到浏览器，优先使用 inline 数据模式。

</details>

## 浏览和传输文件

打开 `/files?device=build-01`，展开目录并选择文件即可预览。图中选中了 `release-notes.md`，右侧渲染了 Markdown 表格和清单，可在「预览」和「源码」之间切换。用右上角的「打开第二窗格」并排查看两个目录，传输前核对源设备、目标设备和路径。

![文件工作区左侧为目录树，右侧预览 release-notes.md 的构建结果和产物清单](images/files.png)

[文件工作区说明](file-workspace.md)列出了预览格式、跨设备复制、传输校验与断线恢复规则。

## 批量操作与定时任务

- **立即执行**。打开 `/batch`，选择目标设备，先用 `pwd` 确认各设备的工作目录，再运行目标命令或分发文件。分别检查每台设备的结果。连接中断后，先确认已完成的操作再重试。
- **按计划执行**。打开 `/tasks`，选择设备、任务类型和执行计划，保存后检查下次运行时间。运行记录和输出可用于排查失败。服务端需保留数据目录，详见[调度器持久化与恢复](scheduler.md)。

## 远程桌面

打开 `/remote-desktop?device=build-01`，点击「连接」。图中 Blender 正在设备侧的 Linux X11 图形会话中运行，Go 客户端将画面传到浏览器。通过「画面与控制」选择捕获源、调整画质或启用输入控制。可用选项取决于设备系统及权限。[远程桌面与平台支持](remote-desktop.md)

![RDev 浏览器远程桌面显示 Linux 设备上的 Blender，视图中打开了示例三维地形](images/remote-desktop.png)

需要外部 VNC Viewer 时，在服务端添加 `--vnc 127.0.0.1:5900`，使用支持 VeNCrypt Plain 的查看器，用户名填设备 ID，密码填设备密码。

## 使用 Agent 读取构建报告

完成服务端模型配置后，打开 `/agent?device=build-01`，选择含有 `build-report.txt` 的工作目录，发送「请读取构建节点上的 build-report.txt，概括检查结果、耗时和产物数量。」展开「读取了」工具卡片查看返回内容，点击文件名可在右侧打开原文。[服务端模型配置](agent-configuration.md) · [Agent 工作区](agent-workspace.md)

![Agent 对话显示展开的 read_file 工具结果和构建摘要，右侧并排显示文件原文](images/agent-operation.png)

截图使用本地模拟模型接口和示例报告。RDev 实际调用了 `read_file`，从本地接入的设备读取报告并显示工具结果。

## 服务端浏览器

`/browser` 打开服务端运行的 Chrome，支持通过选定设备访问网络。需在服务端安装浏览器并显式启用 `--browser`。详见[浏览器与 CDP](browser-cdp.md)。
