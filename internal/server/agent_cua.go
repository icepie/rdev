package server

import (
	"context"
	"encoding/json"
	"fmt"

	"rdev/internal/agent"
)

type cuaTool struct{ automationTool }

func (*cuaTool) Name() string { return "cua" }
func (*cuaTool) Description() string {
	return "Operate the selected client's embedded CUA Driver for native desktop automation. Check `computer action=status` first: when cua=true, read skill `cua-driver/SKILL.md` and `WORKFLOW.md`; when cua=false (pure-Go client), read `cua-driver/CLI.md`. Use `action=tools` for the compact catalog and `action=tools` + `tool=<exact name>` for its full input schema before `action=call` (RDev owns the session; no create_session, session ID, or standalone CLI needed). Discover the exact app/window, take a targeted snapshot (`get_window_state` with `query`/`since:\"latest\"`), and act with returned `element_token` (`<snapshot_id>:N`) or screenshot coordinates; a new snapshot of that window invalidates earlier tokens. Batch known steps with `run_steps` (`observe:{}`) when advertised. Use either `target` or legacy `pid`/`window_id`, never both. Prefer background delivery; a refusal does not authorize foreground escalation. Verify meaningful outcomes from fresh state at checkpoints (`verify_state` or fresh observation); after cancellation or dialog interruption, inspect current state before retrying because delivered input is not rolled back. On macOS, cursor-overlay tools may return `facility_unavailable` while screenshots and input still work. Fall back to `computer` input only for unsupported capability or an absent action, never for permission denial, takeover, or an uncertain result."
}
func (*cuaTool) Schema() json.RawMessage {
	return json.RawMessage(`{"type":"object","properties":{"action":{"type":"string","enum":["tools","call"]},"tool":{"type":"string","maxLength":128,"description":"Exact catalog name: optional for tools to fetch one complete input schema; required for call"},"arguments":{"type":"object","description":"Call arguments matching the selected tool's input schema"},"source":{"type":"string"},"device":{"type":"string"}},"required":["action"],"additionalProperties":false}`)
}
func (t *cuaTool) Summary(raw json.RawMessage) string { return automationSummary(raw) }
func (t *cuaTool) Execute(ctx context.Context, raw json.RawMessage) (string, error) {
	var args struct {
		Action    string          `json:"action"`
		Tool      string          `json:"tool"`
		Arguments json.RawMessage `json:"arguments"`
		Source    string          `json:"source"`
		Device    string          `json:"device"`
	}
	if err := json.Unmarshal(raw, &args); err != nil {
		return "", fmt.Errorf("invalid CUA arguments: %w", err)
	}
	var internalAction string
	switch args.Action {
	case "tools":
		internalAction = "native_tools"
	case "call":
		if args.Tool == "" || len(args.Tool) > 128 {
			return "", fmt.Errorf("cua call requires a tool name from action=tools")
		}
		internalAction = "native"
	default:
		return "", fmt.Errorf("unsupported CUA action %q", args.Action)
	}
	if len(args.Arguments) == 0 {
		args.Arguments = json.RawMessage(`{}`)
	}
	var encoded []byte
	var err error
	if args.Action == "tools" {
		encoded, err = json.Marshal(map[string]any{"action": internalAction, "device": args.Device, "source": args.Source, "tool": args.Tool})
	} else {
		encoded, err = json.Marshal(map[string]any{"action": internalAction, "device": args.Device, "source": args.Source, "tool": args.Tool, "arguments": args.Arguments})
	}
	if err != nil {
		return "", err
	}
	computer := &computerTool{automationTool: t.automationTool}
	return computer.Execute(ctx, encoded)
}

var _ agent.Tool = (*cuaTool)(nil)
