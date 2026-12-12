# 仪表盘增量指标与大规模设备列表

仪表盘首页通过 `/api/clients/events?live=1` 建立一条 Server-Sent Events（SSE）连接。首次连接和重连时，服务端先发送 `devices` 事件，浏览器据此从 `/api/clients` 取得完整设备快照。之后每两秒发送一次 `metrics`。首批覆盖全部设备，后续批次只包含有新采样、主机摘要更新或计数变化的设备。每一项包含设备 ID、会话和转发计数，以及紧凑的 `MetricsSummary`。省略的计数按零处理。

设备注册、断开、替换、地区修改和 GPU 桌面通道变化会触发 `devices` 事件。浏览器收到后重新取得完整快照，服务端也会重置增量记录。设备列表、版本、地区、桌面能力等以快照为准。指标事件只更新已存在的设备，迟到的离线设备 ID 会被忽略。

## 连接失败和旧版本服务端

- 浏览器隐藏页面时会关闭 SSE 和请求，重新显示时恢复连接。
- EventSource 不可用、代理拒绝 `live=1`，或连续数秒没有指标心跳时，浏览器回退到 `/api/clients?live=1`。
- 首页连接正常时，每两分钟重新获取一次快照。其他页面使用 `/api/clients/events` 接收设备变化通知，并定期刷新普通快照。
- 首页每次批量推送都会把摘要订阅延长到接下来 6 秒。单设备监控页优先订阅详细指标，最后一位查看者离开后保留 3 秒，再按当前首页订阅决定是否退回空闲采样。单台设备的订阅指令按顺序异步发送。
- 筛选后超过 60 台设备时，表格只挂载可视区域和少量预渲染行，卡片视图按响应式列分组后虚拟化。

## 地区保存语义

选择“自动识别”后，用户可以单独编辑备注，设备继续使用 GeoIP 或内网识别。选择“清除地区与备注”并保存后，设备恢复自动识别，备注也会移除。

地区文件使用临时文件、`fsync` 和重命名更新。保存成功后目录同步是独立步骤。如果重命名已经完成但目录同步失败，接口返回 `500` 和 `region_directory_sync_failed`。内存和文件中的修改已经生效，浏览器会保留设备列表并提示服务端检查存储。文件解析失败时不会覆盖原文件，修复文件后下一次保存会重新加载。

## 可复现实验

在仓库根目录安装依赖、生成嵌入式 Web 资源，然后运行 Go 基准和数据量回归测试。

```bash
bun install --frozen-lockfile
bun run build
go test ./internal/server -run '^TestDashboardBatchChangesAndSnapshotBudget$' -count=1
go test ./internal/server -run '^$' \
  -bench 'Benchmark(Dashboard|TelemetryState)' \
  -benchtime=500ms -benchmem
```

基准包含完整快照、所有设备变化的增量批次和无变化心跳。`bytes/snapshot` 是 `/api/clients` JSON 大小，`bytes/batch` 是增量事件 JSON 大小，不含 SSE 字段和换行。

本次在 Linux amd64、Go 1.27.5、AMD Ryzen 9 9950X 上测量。模拟设备的主机摘要和桌面能力见 [dashboardFixture](../internal/server/dashboard_benchmark_test.go)。

| 设备数 | 完整快照 | 全部设备变化批次 | 相对快照减少 |
| ---: | ---: | ---: | ---: |
| 100 | 58,982 B | 21,691 B | 63.2% |
| 1,000 | 590,792 B | 216,901 B | 63.3% |
| 5,000 | 2,958,392 B | 1,084,501 B | 63.3% |

单台设备变化只发送一项，空批次为 `[]`。即使没有变化，服务端每个连接仍需扫描在线设备并续订。回归测试要求 1,000 台模拟设备全部变化时，计入 SSE 事件格式开销后的批次大小不超过完整快照的 40%。前后两种方式都需要首次快照，实际流量还取决于设备字段、上下线频率和网络压缩。

`BenchmarkTelemetryState` 只测量创建空设备连接并初始化遥测状态时的分配量。本机从基线版本 `ff9d011` 的 148,000 B/op 降到 608 B/op。两组历史记录随采样逐步分配，共用重叠的采样点。长期运行的内存占用还取决于设备数量、采样频率和记录内容。

## 浏览器验收

[浏览器测试](../scripts/ci/browser-smoke.mjs) 在本机启动 Go 服务端和一个真实 Go 客户端，覆盖首页 SSE、指标进度条、内网地区备注、卡片视图、终端回显、退出帧和文件下载。另一个隔离页面使用 Playwright 模拟列表响应，依次检查 100、1,000 和 5,000 台设备的挂载行数、末尾滚动和筛选。本次在 1440 × 860 的 Chromium 窗口中，三个规模的首屏均挂载 17 个设备行。测试检查行数小于 60，允许字体和布局差异。

在 Linux 上完成上述 Web 构建后，可使用 Node.js、npm 和 Chromium 运行同一脚本。Playwright 版本与 [CI 配置](../.github/workflows/build.yml) 保持一致。

```bash
work=$(mktemp -d)
go build -o "$work/server" ./cmd/rdev-server
go build -o "$work/client" ./cmd/rdev-client
npm install --prefix "$work" --no-save playwright@1.65.1
"$work/node_modules/.bin/playwright" install chromium
node scripts/ci/browser-smoke.mjs \
  --server "$work/server" --client "$work/client" \
  --playwright-root "$work" --artifacts "$work/artifacts"
```
