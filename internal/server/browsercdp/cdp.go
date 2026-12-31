package browsercdp

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"sync"
	"time"

	"github.com/lxzan/gws"
)

// Transport is the HTTP transport for local Chrome DevTools control requests.
// Never let the host's HTTP_PROXY redirect Chrome's local control traffic.
var Transport = &http.Transport{
	Proxy:                 nil,
	DialContext:           (&net.Dialer{Timeout: 5 * time.Second}).DialContext,
	ResponseHeaderTimeout: 10 * time.Second,
}

// Conn is a single-page Chrome DevTools Protocol WebSocket connection.
// A connection belongs to one operation, never a process-wide active page.
// Calls are sequential; unsolicited CDP events are ignored without blocking.
type Conn struct {
	gws.BuiltinEventHandler
	socket  *gws.Conn
	replies chan cdpReply
	done    chan struct{}
	once    sync.Once
	next    int
}

type cdpReply struct {
	ID     int             `json:"id"`
	Result json.RawMessage `json:"result"`
	Error  *struct {
		Message string `json:"message"`
	} `json:"error"`
}

func (c *Conn) OnClose(_ *gws.Conn, _ error) { c.once.Do(func() { close(c.done) }) }

func (c *Conn) OnMessage(_ *gws.Conn, m *gws.Message) {
	defer m.Close()
	var reply cdpReply
	if json.Unmarshal(m.Bytes(), &reply) != nil || reply.ID == 0 {
		return
	}
	select {
	case c.replies <- reply:
	case <-c.done:
	}
}

// Dial opens a page-scoped CDP WebSocket connection against endpoint for target.
func Dial(ctx context.Context, endpoint *url.URL, target string) (*Conn, error) {
	c := &Conn{replies: make(chan cdpReply, 8), done: make(chan struct{})}
	ep := *endpoint
	ep.Scheme = "ws"
	ep.Path = "/devtools/page/" + target
	socket, _, err := gws.NewClient(c, &gws.ClientOption{
		Addr:               ep.String(),
		HandshakeTimeout:   5 * time.Second,
		ReadMaxPayloadSize: 8 << 20,
	})
	if err != nil {
		return nil, err
	}
	c.socket = socket
	go socket.ReadLoop()
	go func() {
		select {
		case <-ctx.Done():
			c.Close()
		case <-c.done:
		}
	}()
	return c, nil
}

// Close closes the underlying WebSocket connection.
func (c *Conn) Close() {
	c.once.Do(func() { close(c.done) })
	_ = c.socket.NetConn().Close()
}

// Call invokes a CDP method and optionally unmarshals the JSON result into out.
func (c *Conn) Call(ctx context.Context, method string, params any, out any) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	c.next++
	data, err := json.Marshal(map[string]any{"id": c.next, "method": method, "params": params})
	if err != nil {
		return err
	}
	_ = c.socket.SetWriteDeadline(time.Now().Add(5 * time.Second))
	if err := c.socket.WriteMessage(gws.OpcodeText, data); err != nil {
		return err
	}
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-c.done:
			return fmt.Errorf("browser connection closed")
		case r := <-c.replies:
			if r.ID != c.next {
				continue
			}
			if r.Error != nil {
				return fmt.Errorf("%s: %s", method, r.Error.Message)
			}
			if out != nil {
				return json.Unmarshal(r.Result, out)
			}
			return nil
		}
	}
}

// FetchJSON sends an HTTP request to Chrome's DevTools JSON endpoint and decodes out.
func FetchJSON(ctx context.Context, endpoint *url.URL, method, path string, out any) error {
	req, err := http.NewRequestWithContext(ctx, method, endpoint.String()+path, nil)
	if err != nil {
		return err
	}
	resp, err := (&http.Client{Transport: Transport, Timeout: 10 * time.Second}).Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return fmt.Errorf("Chrome returned %d", resp.StatusCode)
	}
	return json.NewDecoder(io.LimitReader(resp.Body, 2<<20)).Decode(out)
}

// ValidateNavigationURL verifies that raw is an http(s) URL without embedded credentials.
func ValidateNavigationURL(raw string) error {
	u, err := url.Parse(raw)
	if err != nil || u.Host == "" || (u.Scheme != "http" && u.Scheme != "https") || u.User != nil {
		return fmt.Errorf("use an http(s) URL without embedded credentials")
	}
	return nil
}

// ValidTargetID checks whether id contains only safe Chrome DevTools target ID characters.
func ValidTargetID(id string) bool {
	if id == "" {
		return false
	}
	for _, r := range id {
		if !((r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z') || (r >= '0' && r <= '9') || r == '_' || r == '-') {
			return false
		}
	}
	return true
}

// Evaluate runs a JavaScript expression in the page context via Runtime.evaluate.
func Evaluate(ctx context.Context, c *Conn, expression string) (string, error) {
	var result struct {
		Result struct {
			Value       json.RawMessage `json:"value"`
			Description string          `json:"description"`
		} `json:"result"`
		Exception json.RawMessage `json:"exceptionDetails"`
	}
	if err := c.Call(ctx, "Runtime.evaluate", map[string]any{"expression": expression, "returnByValue": true, "awaitPromise": true}, &result); err != nil {
		return "", err
	}
	if len(result.Exception) > 0 {
		return "", fmt.Errorf("page evaluation failed: %s", result.Result.Description)
	}
	var text string
	if json.Unmarshal(result.Result.Value, &text) == nil {
		return text, nil
	}
	return string(result.Result.Value), nil
}

// WaitDocument waits until document.readyState reaches interactive or complete.
func WaitDocument(ctx context.Context, c *Conn) error {
	timer := time.NewTicker(100 * time.Millisecond)
	defer timer.Stop()
	for {
		state, err := Evaluate(ctx, c, `document.readyState`)
		if err == nil && (state == "interactive" || state == "complete") {
			return nil
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-timer.C:
		}
	}
}

// KeyCode maps a supported DOM key name to its Windows virtual key code.
func KeyCode(key string) int {
	return map[string]int{
		"Enter": 13, "Tab": 9, "Escape": 27, "Backspace": 8, "Delete": 46,
		"ArrowUp": 38, "ArrowDown": 40, "ArrowLeft": 37, "ArrowRight": 39,
		"Home": 36, "End": 35, "PageUp": 33, "PageDown": 34,
	}[key]
}

// InputPair dispatches a press/release pair. CDP disconnects do not release
// held buttons/keys, so on cancellation a short independent connection is used
// to release before acknowledging user takeover.
func InputPair(ctx context.Context, c *Conn, endpoint *url.URL, target, method string, down, up any) error {
	pressErr := c.Call(ctx, method, down, nil)
	releaseErr := c.Call(ctx, method, up, nil)
	if releaseErr != nil {
		cleanup, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		if release, err := Dial(cleanup, endpoint, target); err == nil {
			_ = release.Call(cleanup, method, up, nil)
			release.Close()
		}
	}
	if pressErr != nil {
		return pressErr
	}
	return releaseErr
}
