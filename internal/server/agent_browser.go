package server

import (
	"context"
	_ "embed"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"net/http"
	"time"

	"rdev/internal/server/browsercdp"
)

type browserTool struct{ automationTool }

func (*browserTool) Name() string { return "browser" }
func (*browserTool) Description() string {
	return "Use server-hosted Chrome through the selected device's network (not its installed browser or login profile). Each conversation owns a separate tab. Use snapshot for page text and CSS selectors, screenshot for vision, then click/fill/select/hover/scroll/key. Use wait_for with a selector before interacting with asynchronously loaded content. Select uses the option value in text. Re-snapshot after actions to verify their effect. Never infer page state from an earlier conversation. Device is required in server mode."
}
func (*browserTool) Summary(raw json.RawMessage) string { return automationSummary(raw) }
func (*browserTool) Schema() json.RawMessage {
	return json.RawMessage(`{"type":"object","properties":{"device":{"type":"string"},"action":{"type":"string","enum":["status","open","navigate","snapshot","screenshot","click","fill","select","hover","wait_for","scroll","key","close"]},"url":{"type":"string"},"selector":{"type":"string"},"text":{"type":"string","maxLength":20000},"key":{"type":"string","enum":["Enter","Tab","Escape","Backspace","Delete","ArrowUp","ArrowDown","ArrowLeft","ArrowRight","Home","End","PageUp","PageDown"]},"x":{"type":"integer","minimum":0},"y":{"type":"integer","minimum":0},"deltaX":{"type":"integer","minimum":-2000,"maximum":2000},"deltaY":{"type":"integer","minimum":-2000,"maximum":2000}},"required":["action"],"additionalProperties":false}`)
}

type browserAction struct {
	Device, Action, URL, Selector, Text, Key string
	X, Y, DeltaX, DeltaY                     int
}

func (t *browserTool) Execute(ctx context.Context, raw json.RawMessage) (output string, actionErr error) {
	var a browserAction
	if err := json.Unmarshal(raw, &a); err != nil {
		return "", err
	}
	if !t.srv.BrowserEnabled {
		return "", fmt.Errorf("server browser is disabled")
	}
	if a.Action == "open" || a.Action == "navigate" {
		if err := browsercdp.ValidateNavigationURL(a.URL); err != nil {
			return "", err
		}
	}
	if t.thread.deviceScope != nil {
		scoped, release, scopeErr := t.thread.deviceScope.begin(ctx, a.Device)
		if scopeErr != nil {
			return "", scopeErr
		}
		defer release()
		ctx = scoped
	}
	client, err := t.client(a.Device)
	if err != nil {
		return "", err
	}
	bound := *t
	bound.automationTool = t.forResource("browser:" + client.ID)
	t = &bound

	ctx, finish, err := t.begin(ctx)
	if err != nil {
		return "", err
	}
	defer finish()

	if a.Action == "status" {
		t.srv.browserMu.Lock()
		b := t.srv.browsers[client.ID]
		t.srv.browserMu.Unlock()
		page := t.state.pages[client.ID]
		running := b != nil && b.client == client
		if page.browser != b {
			page.target = ""
		}
		return marshalJobResult(map[string]any{"device": client.ID, "runtime": "server Chrome", "network": "selected client", "running": running, "target": page.target})
	}
	b, err := t.srv.browserFor(ctx, client)
	if err != nil {
		return "", err
	}
	page := t.state.pages[client.ID]
	if page.browser != b {
		if page.cursor != nil {
			page.cursor.Close()
		}
		page = automationPage{browser: b}
	}
	if page.target == "" {
		if a.Action == "close" {
			return "No browser tab is open.", nil
		}
		var target browserTarget
		if err := browsercdp.FetchJSON(ctx, b.endpoint, http.MethodPut, "/json/new?about:blank", &target); err != nil {
			return "", err
		}
		page.target = target.ID
		t.state.pages[client.ID] = page
	}
	t.publish(automationView{Kind: "browser", Device: client.ID, Target: page.target, Base: "/api/browser/view/" + b.capability, Action: a.Action})
	c, err := browsercdp.Dial(ctx, b.endpoint, page.target)
	if err != nil {
		if page.cursor != nil {
			page.cursor.Close()
		}
		delete(t.state.pages, client.ID)
		return "", err
	}
	defer c.Close()
	defer func() {
		if actionErr != nil {
			clearBrowserCursors(t.state)
		}
	}()
	if a.Action == "click" || a.Action == "hover" || a.Action == "scroll" {
		if page.cursor == nil {
			page.cursor, err = browsercdp.NewCursor(ctx, b.endpoint, page.target)
			if err != nil {
				return "", err
			}
			t.state.pages[client.ID] = page
		}
	}
	switch a.Action {
	case "open", "navigate":
		var result struct {
			ErrorText string `json:"errorText"`
		}
		err = c.Call(ctx, "Page.navigate", map[string]any{"url": a.URL}, &result)
		if err == nil && result.ErrorText != "" {
			err = fmt.Errorf("navigation failed: %s", result.ErrorText)
		}
		if err == nil {
			err = browsercdp.WaitDocument(ctx, c)
		}
	case "snapshot":
		return browsercdp.Evaluate(ctx, c, browserSnapshotScript)
	case "screenshot":
		var result struct {
			Data string `json:"data"`
		}
		err = c.Call(ctx, "Page.captureScreenshot", map[string]any{"format": "jpeg", "quality": 75, "captureBeyondViewport": false}, &result)
		if err != nil {
			return "", err
		}
		data, err := base64.StdEncoding.DecodeString(result.Data)
		if err != nil {
			return "", err
		}
		return automationImage(data)
	case "fill":
		if a.Selector == "" {
			return "", fmt.Errorf("fill requires a selector from snapshot")
		}
		selector, _ := json.Marshal(a.Selector)
		text, _ := json.Marshal(a.Text)
		return browsercdp.Evaluate(ctx, c, fmt.Sprintf(`(()=>{const e=document.querySelector(%s);if(!e)throw Error('Element not found');e.focus();if(e instanceof HTMLInputElement || e instanceof HTMLTextAreaElement){const p=e instanceof HTMLInputElement?HTMLInputElement.prototype:HTMLTextAreaElement.prototype;Object.getOwnPropertyDescriptor(p,'value').set.call(e,%s)}else if(e.isContentEditable){e.textContent=%s}else{throw Error('Element is not editable')}e.dispatchEvent(new Event('input',{bubbles:true}));e.dispatchEvent(new Event('change',{bubbles:true}));return 'Text entered'})()`, selector, text, text))
	case "wait_for":
		if a.Selector == "" {
			return "", fmt.Errorf("wait_for requires a selector")
		}
		selector, _ := json.Marshal(a.Selector)
		ticker := time.NewTicker(100 * time.Millisecond)
		defer ticker.Stop()
		for {
			result, e := browsercdp.Evaluate(ctx, c, fmt.Sprintf(`(()=>{const e=document.querySelector(%s);return !!e&&e.getClientRects().length>0&&getComputedStyle(e).visibility!=='hidden'})()`, selector))
			if e != nil {
				return "", e
			}
			if result == "true" {
				break
			}
			select {
			case <-ctx.Done():
				return "", fmt.Errorf("waiting for element %q: %w", a.Selector, ctx.Err())
			case <-ticker.C:
			}
		}
	case "select":
		if a.Selector == "" {
			return "", fmt.Errorf("select requires a selector from snapshot")
		}
		selector, _ := json.Marshal(a.Selector)
		value, _ := json.Marshal(a.Text)
		return browsercdp.Evaluate(ctx, c, fmt.Sprintf(`(()=>{const e=document.querySelector(%s);if(!(e instanceof HTMLSelectElement))throw Error('Select element not found');if(e.disabled)throw Error('Element is disabled');const o=[...e.options].find(o=>o.value===%s);if(!o)throw Error('Option value not found');if(o.disabled||o.parentElement.disabled)throw Error('Option is disabled');e.value=o.value;e.dispatchEvent(new Event('input',{bubbles:true}));e.dispatchEvent(new Event('change',{bubbles:true}));return 'Option selected'})()`, selector, value))
	case "click", "hover":
		x, y := a.X, a.Y
		if a.Selector != "" {
			selector, _ := json.Marshal(a.Selector)
			rect, e := browsercdp.Evaluate(ctx, c, fmt.Sprintf(browserTargetScript, selector))
			if e != nil {
				return "", e
			}
			var point struct{ X, Y int }
			if e = json.Unmarshal([]byte(rect), &point); e != nil {
				return "", e
			}
			x, y = point.X, point.Y
		} else {
			var fields map[string]json.RawMessage
			_ = json.Unmarshal(raw, &fields)
			if fields["x"] == nil || fields["y"] == nil {
				return "", fmt.Errorf("click/hover requires a selector or x/y from a recent screenshot")
			}
		}
		if err = page.cursor.Move(ctx, x, y, a.Action == "click"); err != nil {
			return "", err
		}
		if a.Action == "hover" {
			err = nil // move already dispatched native mouseMoved events.
			break
		}
		// Hover can open menus or move the target during the trajectory. Never
		// click the old point if a selector no longer resolves to that point.
		if a.Selector != "" {
			selector, _ := json.Marshal(a.Selector)
			rect, e := browsercdp.Evaluate(ctx, c, fmt.Sprintf(browserTargetScript, selector))
			if e != nil {
				return "", e
			}
			var point struct{ X, Y int }
			if e = json.Unmarshal([]byte(rect), &point); e != nil {
				return "", e
			}
			if point.X != x || point.Y != y {
				return "", fmt.Errorf("target moved during cursor motion; take a fresh snapshot")
			}
		}
		if err = page.cursor.Place(ctx, x, y, true); err != nil {
			return "", err
		}
		down := map[string]any{"type": "mousePressed", "x": x, "y": y, "button": "left", "clickCount": 1}
		up := map[string]any{"type": "mouseReleased", "x": x, "y": y, "button": "left", "clickCount": 1}
		err = browsercdp.InputPair(ctx, c, b.endpoint, page.target, "Input.dispatchMouseEvent", down, up)
	case "scroll":
		if err = page.cursor.Move(ctx, a.X, a.Y, false); err != nil {
			return "", err
		}
		err = c.Call(ctx, "Input.dispatchMouseEvent", map[string]any{"type": "mouseWheel", "x": a.X, "y": a.Y, "deltaX": a.DeltaX, "deltaY": a.DeltaY}, nil)
	case "key":
		code := browsercdp.KeyCode(a.Key)
		if code == 0 {
			return "", fmt.Errorf("unsupported key")
		}
		down := map[string]any{"type": "keyDown", "key": a.Key, "windowsVirtualKeyCode": code}
		up := map[string]any{"type": "keyUp", "key": a.Key, "windowsVirtualKeyCode": code}
		if a.Key == "Enter" {
			down["text"] = "\r"
		}
		err = browsercdp.InputPair(ctx, c, b.endpoint, page.target, "Input.dispatchKeyEvent", down, up)
	case "close":
		if page.cursor != nil {
			page.cursor.Close()
		}
		err = c.Call(ctx, "Page.close", map[string]any{}, nil)
		delete(t.state.pages, client.ID)
		t.publish(automationView{})
	default:
		return "", fmt.Errorf("unsupported browser action %q", a.Action)
	}
	if err != nil {
		return "", err
	}
	return marshalJobResult(map[string]string{"device": client.ID, "target": page.target, "action": a.Action, "status": "completed"})
}

//go:embed browser_snapshot.js
var browserSnapshotScript string

//go:embed browser_target.js
var browserTargetScript string

// Caller holds opMu: no input can race disposal or recreate a retired cursor.
func clearBrowserCursors(state *agentAutomation) {
	for device, page := range state.pages {
		if page.cursor != nil {
			page.cursor.Close()
			page.cursor = nil
			state.pages[device] = page
		}
	}
}
