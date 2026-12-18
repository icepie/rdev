package clientui

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

// ErrGUINotBuilt indicates the binary was compiled without GUI support.
var ErrGUINotBuilt = errors.New("gui support is not compiled into this binary")

// LaunchOptions passes CLI flags and metadata into the GUI runner.
type LaunchOptions struct {
	Version        string
	UpdaterApp     string
	ServerURL      string
	ServerExplicit bool
	ClientID       string
	DisplayName    string
	Password       string
	Shell          string
	AutoUpdate     bool
	UpdateInterval time.Duration
	ReconnectMin   time.Duration
	ReconnectMax   time.Duration
	InitialScheme  string
}

// SavedConfig stores user preferences shared between Go and Rust GUI clients.
type SavedConfig struct {
	ServerURL        string   `json:"server_url"`
	ClientID         string   `json:"client_id"`
	DisplayName      string   `json:"display_name"`
	RememberPassword bool     `json:"remember_password"`
	Password         string   `json:"password,omitempty"`
	Shell            string   `json:"shell"`
	AutoUpdate       bool     `json:"auto_update"`
	AutoConnect      bool     `json:"auto_connect"`
	Theme            string   `json:"theme"` // "system" | "light" | "dark"
	TrustedServers   []string `json:"trusted_servers,omitempty"`
	RecentServers    []string `json:"recent_servers,omitempty"`
}

// SchemeRequest represents a validated rdev:// deep link.
type SchemeRequest struct {
	Action      string // "connect" or "open"
	ServerURL   string
	ClientID    string
	DisplayName string
	Password    string
	AutoConnect bool
	Raw         string
}

// ModeFlags holds explicit CLI/env GUI mode overrides.
type ModeFlags struct {
	ForceGUI    bool
	DisableGUI  bool
	EnvGUI      string
	EnvNoGUI    string
	HasGUIBuilt bool
}

// ResolveLaunchMode decides whether to launch in GUI mode and returns a
// human-readable reason when falling back to headless CLI mode.
func ResolveLaunchMode(flags ModeFlags) (bool, string) {
	if !flags.HasGUIBuilt {
		return false, "GUI support not built into this binary"
	}
	if flags.DisableGUI {
		return false, "--no-gui specified"
	}
	if parseTruthy(flags.EnvNoGUI) {
		return false, "RDEV_NO_GUI is set"
	}
	if flags.EnvGUI != "" && parseFalsy(flags.EnvGUI) && !flags.ForceGUI {
		return false, "RDEV_GUI is disabled"
	}
	if flags.ForceGUI || parseTruthy(flags.EnvGUI) {
		return true, "explicitly enabled"
	}
	ok, reason := HasGUIEnvironment()
	if !ok {
		return false, reason
	}
	return true, "GUI environment detected"
}

func parseTruthy(v string) bool {
	switch strings.ToLower(strings.TrimSpace(v)) {
	case "1", "true", "yes", "y", "on", "enable", "enabled":
		return true
	default:
		return false
	}
}

func parseFalsy(v string) bool {
	switch strings.ToLower(strings.TrimSpace(v)) {
	case "0", "false", "no", "n", "off", "disable", "disabled":
		return true
	default:
		return false
	}
}

// ConfigPath returns the shared GUI preferences file path.
func ConfigPath() (string, error) {
	base, err := os.UserConfigDir()
	if err != nil || strings.TrimSpace(base) == "" {
		home, herr := os.UserHomeDir()
		if herr != nil {
			return "", herr
		}
		base = filepath.Join(home, ".config")
	}
	return filepath.Join(base, "rdev", "client-ui.json"), nil
}

// LoadSavedConfig reads persisted GUI preferences, returning defaults when absent.
func LoadSavedConfig() SavedConfig {
	cfg := SavedConfig{
		AutoUpdate: true,
		Theme:      "system",
	}
	path, err := ConfigPath()
	if err != nil {
		return cfg
	}
	data, err := os.ReadFile(path)
	if err != nil {
		return cfg
	}
	_ = json.Unmarshal(data, &cfg)
	if cfg.Theme != "light" && cfg.Theme != "dark" && cfg.Theme != "system" {
		cfg.Theme = "system"
	}
	return cfg
}

// SaveConfig persists GUI preferences atomically.
func SaveConfig(cfg SavedConfig) error {
	if !cfg.RememberPassword {
		cfg.Password = ""
	}
	path, err := ConfigPath()
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(path), 0o700); err != nil {
		return err
	}
	data, err := json.MarshalIndent(cfg, "", "  ")
	if err != nil {
		return err
	}
	tmp := path + ".tmp"
	if err := os.WriteFile(tmp, data, 0o600); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// NormalizeServerList cleans a comma-separated list of rdev server endpoints.
func NormalizeServerList(raw string) string {
	parts := strings.Split(raw, ",")
	out := make([]string, 0, len(parts))
	for _, p := range parts {
		u := strings.TrimSpace(p)
		if u == "" {
			continue
		}
		for _, scheme := range []string{"tcp", "kcp", "udp", "ws", "wss", "http", "https"} {
			prefix := scheme + "://"
			if strings.HasPrefix(u, scheme+":///") {
				u = prefix + strings.TrimLeft(u[len(prefix):], "/")
			}
		}
		if !strings.Contains(u, "://") {
			u = "tcp://" + u
		}
		out = append(out, u)
	}
	return strings.Join(out, ",")
}

// IsTrustedServer checks whether normalizedServer already appears in trusted.
func IsTrustedServer(trusted []string, serverURL string) bool {
	want := NormalizeServerList(serverURL)
	if want == "" {
		return false
	}
	for _, item := range trusted {
		if strings.EqualFold(NormalizeServerList(item), want) {
			return true
		}
	}
	return false
}

// RememberTrustedServer appends serverURL to trusted and recent lists (deduped).
func RememberTrustedServer(cfg *SavedConfig, serverURL string) {
	norm := NormalizeServerList(serverURL)
	if norm == "" {
		return
	}
	if !IsTrustedServer(cfg.TrustedServers, norm) {
		cfg.TrustedServers = append(cfg.TrustedServers, norm)
	}
	nextRecent := make([]string, 0, len(cfg.RecentServers)+1)
	nextRecent = append(nextRecent, norm)
	for _, item := range cfg.RecentServers {
		if !strings.EqualFold(NormalizeServerList(item), norm) {
			nextRecent = append(nextRecent, item)
		}
		if len(nextRecent) >= 8 {
			break
		}
	}
	cfg.RecentServers = nextRecent
}

// ParseSchemeURL parses and strictly validates an rdev:// URL.
func ParseSchemeURL(raw string) (SchemeRequest, error) {
	trimmed := strings.TrimSpace(raw)
	u, err := url.Parse(trimmed)
	if err != nil {
		return SchemeRequest{}, fmt.Errorf("invalid url: %w", err)
	}
	if !strings.EqualFold(u.Scheme, "rdev") {
		return SchemeRequest{}, fmt.Errorf("unsupported scheme %q", u.Scheme)
	}
	if u.User != nil {
		return SchemeRequest{}, errors.New("userinfo is not allowed in rdev:// URL")
	}
	action := strings.ToLower(strings.TrimSpace(u.Host))
	if action == "" {
		action = strings.ToLower(strings.Trim(strings.TrimSpace(u.Path), "/"))
	}
	if action == "" {
		action = "open"
	}
	if action != "connect" && action != "open" {
		return SchemeRequest{}, fmt.Errorf("unsupported action %q", action)
	}
	req := SchemeRequest{
		Action: action,
		Raw:    trimmed,
	}
	if action == "open" {
		return req, nil
	}
	q := u.Query()
	server := strings.TrimSpace(q.Get("server"))
	if server == "" {
		return SchemeRequest{}, errors.New("missing server parameter")
	}
	if err := validateEndpoints(server); err != nil {
		return SchemeRequest{}, err
	}
	req.ServerURL = NormalizeServerList(server)
	req.ClientID = sanitizeSingleLine(q.Get("id"), 128)
	req.DisplayName = sanitizeSingleLine(q.Get("name"), 128)
	req.Password = sanitizeSingleLine(q.Get("password"), 256)
	req.AutoConnect = parseTruthy(q.Get("auto"))
	return req, nil
}

func validateEndpoints(raw string) error {
	if strings.ContainsAny(raw, "\r\n\t ") {
		return errors.New("server parameter contains whitespace or control characters")
	}
	parts := strings.Split(raw, ",")
	if len(parts) == 0 || len(parts) > 8 {
		return errors.New("invalid endpoint count")
	}
	for _, part := range parts {
		part = strings.TrimSpace(part)
		if part == "" {
			return errors.New("empty endpoint in server list")
		}
		if !strings.Contains(part, "://") {
			part = "tcp://" + part
		}
		ep, err := url.Parse(part)
		if err != nil || ep.Hostname() == "" {
			return fmt.Errorf("invalid endpoint %q", part)
		}
		switch strings.ToLower(ep.Scheme) {
		case "tcp", "kcp", "udp", "ws", "wss", "http", "https":
		default:
			return fmt.Errorf("disallowed endpoint scheme %q", ep.Scheme)
		}
	}
	return nil
}

func sanitizeSingleLine(v string, maxLen int) string {
	v = strings.TrimSpace(v)
	v = strings.ReplaceAll(v, "\r", "")
	v = strings.ReplaceAll(v, "\n", "")
	if len(v) > maxLen {
		v = v[:maxLen]
	}
	return v
}

// FindSchemeArg extracts the first rdev:// argument from argv, if any.
func FindSchemeArg(args []string) string {
	for _, a := range args {
		if strings.HasPrefix(strings.ToLower(strings.TrimSpace(a)), "rdev://") {
			return strings.TrimSpace(a)
		}
	}
	return ""
}

// LogEntry holds a single captured log line.
type LogEntry struct {
	Time  time.Time
	Level string // "INFO" | "WARN" | "ERROR"
	Text  string
}

// LogRing is a thread-safe bounded log collector that implements io.Writer.
type LogRing struct {
	mu       sync.Mutex
	maxLines int
	entries  []LogEntry
	partial  bytes.Buffer
	onAppend func()
}

// NewLogRing creates a bounded log buffer.
func NewLogRing(maxLines int, onAppend func()) *LogRing {
	if maxLines <= 0 {
		maxLines = 1000
	}
	return &LogRing{
		maxLines: maxLines,
		entries:  make([]LogEntry, 0, min(maxLines, 256)),
		onAppend: onAppend,
	}
}

func (r *LogRing) Write(p []byte) (int, error) {
	r.mu.Lock()
	r.partial.Write(p)
	appended := false
	for {
		line, err := r.partial.ReadString('\n')
		if err != nil {
			// Put unfinished fragment back.
			r.partial.WriteString(line)
			break
		}
		text := strings.TrimRight(line, "\r\n")
		if text == "" {
			continue
		}
		r.entries = append(r.entries, LogEntry{
			Time:  time.Now(),
			Level: inferLogLevel(text),
			Text:  text,
		})
		if len(r.entries) > r.maxLines {
			r.entries = r.entries[len(r.entries)-r.maxLines:]
		}
		appended = true
	}
	cb := r.onAppend
	r.mu.Unlock()
	if appended && cb != nil {
		cb()
	}
	return len(p), nil
}

// Snapshot returns a copy of all buffered log entries.
func (r *LogRing) Snapshot() []LogEntry {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]LogEntry, len(r.entries))
	copy(out, r.entries)
	return out
}

// Clear empties the ring buffer.
func (r *LogRing) Clear() {
	r.mu.Lock()
	r.entries = r.entries[:0]
	r.mu.Unlock()
}

func inferLogLevel(line string) string {
	lower := strings.ToLower(line)
	switch {
	case strings.Contains(lower, "error") || strings.Contains(lower, "failed") || strings.Contains(lower, "fatal"):
		return "ERROR"
	case strings.Contains(lower, "warn") || strings.Contains(lower, "reconnecting") || strings.Contains(lower, "disconnected"):
		return "WARN"
	default:
		return "INFO"
	}
}
