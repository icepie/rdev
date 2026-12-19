# 配置 Web Agent

[文档中心](README.md) · [Agent 工作区](agent-workspace.md) · [部署与访问控制](deployment.md)

基础 SSH、文件和监控功能可独立使用。要在浏览器使用 Agent，先在服务端配置模型，再打开 `/agent?device=build-01`。Agent 能操作所选设备上的文件、Shell 和支持的桌面工具，请限制管理员令牌的分发范围。

从界面查看设备文件、工具输出和回复的步骤见[构建报告示例](workflows.md#使用-agent-读取构建报告)。

## 单一模型

向服务端进程注入 `RDEV_AGENT_API_KEY`，按供应商要求设置以下变量，然后按[部署指南](deployment.md)重启服务端。

| 环境变量 | 对应参数 | 默认值或用途 |
| --- | --- | --- |
| `RDEV_AGENT_BASE_URL` | `--agent-base-url` | `https://api.openai.com/v1` |
| `RDEV_AGENT_MODEL` | `--agent-model` | `gpt-4o-mini` |
| `RDEV_AGENT_MAX_TURNS` | `--agent-max-turns` | `0` 表示不限制轮数 |
| `RDEV_AGENT_SESSION_TTL` | `--agent-session-ttl` | `720h`，设为 `0` 关闭会话持久化 |

## 多家供应商与模型切换

在服务端设置 `RDEV_AGENT_CONFIG=/etc/rdev/model-config.json` 或添加 `--agent-config /etc/rdev/model-config.json`。配置文件优先于单模型参数。将示例里的密钥变量注入服务端环境，按实际账号可用的模型调整 ID。重启后，在工作区顶部检查模型选择器。

`model-config.json` 示例（容忍 `opencode_npm` 等多余字段，`api_key` 支持 `${ENV_VAR}`）：

```json
{
  "version": 1,
  "default_model": "deepseek/deepseek-chat",
  "providers": [
    {
      "id": "deepseek",
      "name": "DeepSeek",
      "base_url": "https://api.deepseek.com/v1",
      "api_key": "${DEEPSEEK_API_KEY}",
      "models": [
        {"id": "deepseek-chat", "name": "DeepSeek Chat"},
        {"id": "deepseek-reasoner", "name": "DeepSeek Reasoner", "reasoning": true}
      ]
    }
  ]
}
```

## 接口与推理参数

提供方或单个模型可设置 `"api": "openai-responses"` 使用 `/responses`，模型级设置优先。省略 `api` 或设置 `"openai-completions"` 沿用 `/chat/completions`；未知值会报配置错误。`base_url` 填接口根路径（通常以 `/v1` 结尾），不包含 `/responses`。保持供应商实际支持的模型 ID 不变。

Responses 使用 SSE 和 `store: false`，支持函数工具、图片输入、推理摘要及 usage；同一提供方/地址/模型的原始输出条目随历史保存，用于加密推理与助手 phase 的续轮。切换提供方或模型后退回普通消息/工具历史，不复用原始条目。当前不包含 Responses WebSocket、供应商托管工具或完整 OMP RPC。

Anthropic 原生 Messages 可设置 `"api": "anthropic-messages"`，使用 `/messages`、`x-api-key` 和 `anthropic-version: 2023-06-01`。`base_url` 同样填含 `/v1` 的接口根路径；不使用 Claude 登录/OAuth 凭证。支持流式文本、工具调用/结果、发送图片与工具返回图片、思考签名和 usage（包含缓存输入）。

模型级 `maxTokens` 是输出上限，默认 8192；应按所用模型能力配置。开启可调思考时，同时配置 `"reasoning": true` 和明确的 `thinking.mode`，不根据模型名推测：

- `"thinking": {"mode": "anthropic-adaptive"}`：使用 adaptive 与 low/medium/high effort；界面只提供低、中、高三档；旧客户端或旧偏好的 off 映射为 low，因为此类模型不能关闭思考。
- `"thinking": {"mode": "anthropic-budget"}`：low/medium/high 默认预算为 1024/4096/8192，最多占用 `maxTokens - 1024`，为回答留出空间。可在 thinking 中显式设置 `budgetTokens`；预算需至少 1024 且低于输出上限 1024。off 不发送 thinking 设置。
- 只有确认模型支持 `thinking.display` 时，才设置 `"supportsDisplay": true`，请求可见的 summarized 思考；默认不发送该字段。未配置 thinking 时不主动开启思考参数。

完整的签名/隐藏思考块随本地历史持久化，仅同提供方/地址/模型续轮使用；浏览器只收到可读思考文本。切换模型、失败或取消不会回放无效的签名块。该适配不包含 Anthropic 托管工具、Bedrock/Vertex、OAuth 或服务端压缩 API；`/compact` 仍使用 rdev 的会话摘要实现。

## 会话保留

会话按设备和线程写入 `<data>/agent/sessions/<device>/<thread>.jsonl`。刷新页面或关闭浏览器后，服务端继续执行当前轮次。默认在启动时及每小时清理超过 30 天没有更新的历史。历史可能含有设备上的命令、文件内容和模型回复，请保护数据目录和备份。
