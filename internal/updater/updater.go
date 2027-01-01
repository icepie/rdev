package updater

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"time"
)

const repo = "icepie/rdev"

// updatePublicKeyB64 is the embedded ed25519 public key (base64, 32 bytes)
// used to verify release asset signatures. Assets are signed in CI by
// scripts/sign with the private key stored in the RDEV_UPDATE_SIGNING_KEY
// GitHub secret; unsigned or tampered downloads must never be applied.
const updatePublicKeyB64 = "Pa4+y7+NfEePgrARhyqEUxQleTgClgUpelbvcoi77Qk="

var updatePublicKey = mustDecodePublicKey(updatePublicKeyB64)

func mustDecodePublicKey(b64 string) ed25519.PublicKey {
	key, err := base64.StdEncoding.DecodeString(b64)
	if err != nil || len(key) != ed25519.PublicKeySize {
		panic("invalid embedded update public key")
	}
	return ed25519.PublicKey(key)
}

var defaultProxyPrefixes = []string{
	"",
	"https://gh-proxy.com/",
	"https://gh-proxy.net/",
	"https://gh.llkk.cc/",
	"https://hub.gitmirror.com/",
}

type Config struct {
	App           string
	Version       string
	Enabled       bool
	Interval      time.Duration
	Logger        *log.Logger
	ServerURLFunc func() (baseURL string, serverOnly bool)
}

// Options configures an on-demand self-update check.
type Options struct {
	TargetVersion string
	TargetFlavor  string
	ServerBaseURL string
	ServerOnly    bool
}

// ApplyResult describes the outcome of an on-demand update check/apply.
type ApplyResult struct {
	Status         string // "updating", "up_to_date", "unsupported", "error"
	CurrentVersion string
	TargetVersion  string
	TargetFlavor   string
	ExecutablePath string
	Updated        bool
	Message        string
}

var (
	applyMu           sync.Mutex
	initialExecutable string
)

func init() {
	if exe, err := os.Executable(); err == nil && exe != "" {
		if resolved, err := filepath.EvalSymlinks(exe); err == nil && resolved != "" {
			exe = resolved
		}
		initialExecutable = cleanSelfExecutablePath(exe)
	}
}

// cleanSelfExecutablePath strips Linux's " (deleted)" suffix and unwraps any
// minio/selfupdate ".<name>.old" backup naming so repeated updates or post-apply
// restarts always target the real binary path rather than a renamed/unlinked
// ".old" path (which caused "rename .foo.old ..foo.old.old: no such file").
func cleanSelfExecutablePath(raw string) string {
	p := strings.TrimSpace(raw)
	if p == "" {
		return ""
	}
	p = strings.TrimSuffix(p, " (deleted)")
	dir := filepath.Dir(p)
	base := filepath.Base(p)
	for strings.HasPrefix(base, ".") && strings.HasSuffix(base, ".old") && len(base) > len("..old") {
		unwrapped := strings.TrimSuffix(strings.TrimPrefix(base, "."), ".old")
		if unwrapped == "" {
			break
		}
		base = unwrapped
	}
	return filepath.Join(dir, base)
}

func resolveSelfExecutable() (string, error) {
	if initialExecutable != "" {
		initialExecutable = cleanSelfExecutablePath(initialExecutable)
		// A process can survive an earlier self-replacement while its cached
		// path has since been removed. Never hand that stale path to
		// selfupdate, which would try to rename it to a second-level .old file.
		if _, err := os.Stat(initialExecutable); err == nil {
			return initialExecutable, nil
		}
	}
	exe, err := os.Executable()
	if err != nil {
		return "", err
	}
	if resolved, err := filepath.EvalSymlinks(exe); err == nil && resolved != "" {
		exe = resolved
	}
	cleaned := cleanSelfExecutablePath(exe)
	if _, err := os.Stat(cleaned); err == nil {
		return cleaned, nil
	}
	// os.Executable may point at a deleted inode on Linux. In that state an
	// in-place update cannot be made safely, so report a clear error instead of
	// letting minio/selfupdate emit a misleading rename .old -> ..old.old.
	return "", fmt.Errorf("executable path %q is no longer present", cleaned)
}

// SupportsSelfUpdate reports whether this build/version can perform verified
// binary self-update on the current platform.
func SupportsSelfUpdate(version string) bool {
	if runtime.GOOS == "android" {
		return false
	}
	cur := normalizeVersion(version)
	return cur != "" && cur != "dev"
}

// RestartSelf re-executes the current binary with its original arguments.
func RestartSelf() error {
	return restartSelf()
}

// RestartWithArgs re-executes exePath (or the resolved self executable if
// empty) with the provided arguments.
func RestartWithArgs(exePath string, args []string) error {
	return restartWithArgs(exePath, args)
}

func isTempRunnerPath(p string) bool {
	lower := strings.ToLower(filepath.Clean(p))
	return strings.Contains(lower, string(os.PathSeparator)+"rdev-run-") ||
		strings.Contains(lower, string(os.PathSeparator)+"rdev-run.")
}

func persistentFallbackExePath(flavor string) (string, error) {
	baseName := "rdev-client"
	if runtime.GOOS == "windows" {
		baseName += ".exe"
	}
	var candidates []string
	if runtime.GOOS == "windows" {
		if local := strings.TrimSpace(os.Getenv("LOCALAPPDATA")); local != "" {
			candidates = append(candidates, filepath.Join(local, "rdev", "runtime"))
		}
		if home, err := os.UserHomeDir(); err == nil && home != "" {
			candidates = append(candidates, filepath.Join(home, ".rdev", "runtime"))
		}
	} else {
		if xdg := strings.TrimSpace(os.Getenv("XDG_DATA_HOME")); xdg != "" {
			candidates = append(candidates, filepath.Join(xdg, "rdev", "bin"))
		}
		if home, err := os.UserHomeDir(); err == nil && home != "" {
			candidates = append(candidates,
				filepath.Join(home, ".local", "share", "rdev", "bin"),
				filepath.Join(home, ".cache", "rdev", "bin"),
			)
		}
	}
	for _, dir := range candidates {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			continue
		}
		if runtime.GOOS == "windows" {
			// Use a stable subdirectory per flavor or pid-free slot; rename works if unused.
			name := baseName
			if flavor != "" {
				name = fmt.Sprintf("rdev-%s.exe", flavor)
			}
			return filepath.Join(dir, name), nil
		}
		return filepath.Join(dir, baseName), nil
	}
	return "", errors.New("no writable persistent runtime directory available for update")
}

// resolveInstallExecutable determines where the updated or switched binary
// should be installed. On Windows, temp runner directories (run.ps1's
// rdev-run-*) are cleaned up when the parent exits, so we relocate into a
// persistent user directory. On Unix, if OS temp cleanup deleted the running
// binary out from under us, we recover by installing into a persistent dir.
func resolveInstallExecutable(flavor string) (string, error) {
	exe, err := resolveSelfExecutable()
	if err == nil {
		if runtime.GOOS == "windows" && isTempRunnerPath(exe) {
			if fallback, fbErr := persistentFallbackExePath(flavor); fbErr == nil {
				return fallback, nil
			}
		}
		return exe, nil
	}
	// Original binary was unlinked (e.g. macOS/Linux /tmp periodic cleanup).
	// Recover cleanly by installing into a persistent user-writable path.
	return persistentFallbackExePath(flavor)
}

type releaseInfo struct {
	TagName    string         `json:"tag_name"`
	Draft      bool           `json:"draft"`
	Prerelease bool           `json:"prerelease"`
	Assets     []releaseAsset `json:"assets"`
}

type releaseAsset struct {
	Name string `json:"name"`
	URL  string `json:"browser_download_url"`
}

func Start(ctx context.Context, cfg Config) {
	if !cfg.Enabled {
		return
	}
	if cfg.Interval <= 0 {
		cfg.Interval = time.Minute
	}
	if cfg.Logger == nil {
		cfg.Logger = log.Default()
	}
	go run(ctx, cfg)
}

func run(ctx context.Context, cfg Config) {
	failureLog := updateFailureLogger{summaryEvery: 15 * time.Minute}
	timer := time.NewTimer(time.Minute)
	defer timer.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-timer.C:
			updated, err := CheckAndApply(ctx, cfg)
			if err != nil {
				if ctx.Err() != nil {
					return
				}
				failureLog.record(cfg.Logger, err, time.Now())
			} else if updated {
				cfg.Logger.Printf("auto-update applied; restarting into new version")
				if err := restartSelf(); err != nil {
					cfg.Logger.Printf("auto-update restart failed: %v", err)
				}
				return
			} else {
				failureLog.recovered(cfg.Logger)
			}
			timer.Reset(cfg.Interval)
		}
	}
}

type updateFailureLogger struct {
	lastErr      string
	suppressed   int
	lastLoggedAt time.Time
	summaryEvery time.Duration
}

func (l *updateFailureLogger) record(logger *log.Logger, err error, now time.Time) {
	message := err.Error()
	if l.summaryEvery <= 0 {
		l.summaryEvery = 15 * time.Minute
	}
	if message != l.lastErr {
		if l.lastErr != "" && l.suppressed > 0 {
			logger.Printf("auto-update check changed after suppressing %d repeated failures", l.suppressed)
		}
		l.lastErr = message
		l.suppressed = 0
		l.lastLoggedAt = now
		logger.Printf("auto-update check failed: %v", err)
		return
	}
	l.suppressed++
	if now.Sub(l.lastLoggedAt) >= l.summaryEvery {
		logger.Printf("auto-update check still failing; suppressed %d repeated failures: %v", l.suppressed, err)
		l.suppressed = 0
		l.lastLoggedAt = now
	}
}

func (l *updateFailureLogger) recovered(logger *log.Logger) {
	if l.lastErr == "" {
		return
	}
	if l.suppressed > 0 {
		logger.Printf("auto-update check recovered; suppressed %d repeated failures", l.suppressed)
	}
	l.lastErr = ""
	l.suppressed = 0
	l.lastLoggedAt = time.Time{}
}

func CheckAndApply(ctx context.Context, cfg Config) (bool, error) {
	var opts Options
	if cfg.ServerURLFunc != nil {
		opts.ServerBaseURL, opts.ServerOnly = cfg.ServerURLFunc()
	}
	res, err := CheckAndApplyWithOptions(ctx, cfg, opts)
	return res.Updated, err
}

// CheckAndApplyWithOptions checks for a newer signed release, downloads it
// (preferring opts.ServerBaseURL's /download-release-proxy when provided, then
// falling back to GitHub + configured proxies), verifies its detached ed25519
// signature against the embedded public key, and replaces the running binary.
func CheckAndApplyWithOptions(ctx context.Context, cfg Config, opts Options) (ApplyResult, error) {
	current := normalizeVersion(cfg.Version)
	if runtime.GOOS == "android" {
		return ApplyResult{
			Status:         "unsupported",
			CurrentVersion: current,
			Message:        "Android requires manual APK installation",
		}, nil
	}
	if current == "" || current == "dev" {
		return ApplyResult{
			Status:         "unsupported",
			CurrentVersion: "dev",
			Message:        "development builds cannot self-update",
		}, nil
	}
	if !applyMu.TryLock() {
		return ApplyResult{
			Status:         "updating",
			CurrentVersion: current,
			Message:        "update already in progress",
		}, nil
	}
	defer applyMu.Unlock()

	specs, err := resolveTargetAssets(cfg.App, opts.TargetFlavor)
	if err != nil {
		return ApplyResult{
			Status:         "unsupported",
			CurrentVersion: "v" + current,
			TargetFlavor:   strings.TrimSpace(opts.TargetFlavor),
			Message:        err.Error(),
		}, nil
	}

	baseURL := normalizeServerBaseURL(opts.ServerBaseURL)
	if baseURL == "" && opts.ServerOnly {
		return ApplyResult{
			Status:         "error",
			CurrentVersion: "v" + current,
			TargetFlavor:   specs[0].targetFlavor,
			Message:        "server-hosted updates enabled, waiting for server URL",
		}, errors.New("server-hosted updates enabled, waiting for server URL")
	}

	var (
		selectedSpec targetAssetSpec
		targetTag    string
		selectedData []byte
		stagedArch   *stagedRustArchive
		lastErr      error
		preflightErr error
	)

	for _, spec := range specs {
		assetName := spec.assetName
		var (
			tag     string
			data    []byte
			sigData []byte
			srvErr  error
		)
		if baseURL != "" {
			tag, data, sigData, srvErr = fetchSignedAssetFromServer(ctx, baseURL, assetName, current, opts.TargetVersion, spec.flavorSwitch)
			if srvErr == nil && data == nil {
				return ApplyResult{
					Status:         "up_to_date",
					CurrentVersion: "v" + current,
					TargetVersion:  tag,
					TargetFlavor:   spec.targetFlavor,
					Message:        "already on latest version",
				}, nil
			}
			if srvErr != nil && opts.ServerOnly {
				lastErr = fmt.Errorf("server update (%s) %s: %w", baseURL, assetName, srvErr)
				continue
			}
		}
		if data == nil {
			var ghErr error
			tag, data, sigData, ghErr = fetchSignedAssetFromGitHub(ctx, assetName, current, spec.flavorSwitch)
			if ghErr != nil {
				if srvErr != nil {
					lastErr = fmt.Errorf("server proxy: %v; github: %w", srvErr, ghErr)
				} else {
					lastErr = ghErr
				}
				continue
			}
			if data == nil {
				return ApplyResult{
					Status:         "up_to_date",
					CurrentVersion: "v" + current,
					TargetVersion:  tag,
					TargetFlavor:   spec.targetFlavor,
					Message:        "already on latest version",
				}, nil
			}
		}

		// Security: every download path (server proxy, third-party mirrors, direct
		// GitHub) is untrusted until verified against the embedded ed25519 key.
		if err := verifyAssetSignature(updatePublicKey, data, sigData); err != nil {
			return ApplyResult{
				Status:         "error",
				CurrentVersion: "v" + current,
				TargetVersion:  tag,
				TargetFlavor:   spec.targetFlavor,
				Message:        err.Error(),
			}, fmt.Errorf("release %s asset %s rejected: %w", tag, assetName, err)
		}

		// Reliability: pre-flight the staged binary (--version) in a temp dir
		// BEFORE touching the running executable, so missing shared libraries
		// or ABI mismatches fall back cleanly or keep the current client online.
		if spec.isArchive {
			staged, pfErr := stageAndPreflightRustArchive(ctx, assetName, data)
			if pfErr != nil {
				preflightErr = fmt.Errorf("%s: %w", assetName, pfErr)
				lastErr = preflightErr
				continue
			}
			stagedArch = staged
		} else {
			if pfErr := stageAndPreflightBinary(ctx, assetName, data); pfErr != nil {
				preflightErr = fmt.Errorf("%s: %w", assetName, pfErr)
				lastErr = preflightErr
				continue
			}
			selectedData = data
		}
		selectedSpec = spec
		targetTag = tag
		break
	}

	if stagedArch == nil && len(selectedData) == 0 {
		finalErr := preflightErr
		if finalErr == nil {
			finalErr = lastErr
		}
		if finalErr == nil {
			finalErr = errors.New("no compatible release asset found")
		}
		return ApplyResult{
			Status:         "error",
			CurrentVersion: "v" + current,
			TargetVersion:  targetTag,
			TargetFlavor:   specs[0].targetFlavor,
			Message:        finalErr.Error(),
		}, finalErr
	}
	if stagedArch != nil {
		defer stagedArch.cleanup()
	}

	targetExe, err := resolveInstallExecutable(selectedSpec.targetFlavor)
	if err != nil {
		return ApplyResult{
			Status:         "error",
			CurrentVersion: "v" + current,
			TargetVersion:  targetTag,
			TargetFlavor:   selectedSpec.targetFlavor,
			Message:        err.Error(),
		}, fmt.Errorf("resolve executable path: %w", err)
	}
	if stagedArch != nil {
		if err := installStagedRustArchive(stagedArch, targetExe); err != nil {
			return ApplyResult{
				Status:         "error",
				CurrentVersion: "v" + current,
				TargetVersion:  targetTag,
				TargetFlavor:   selectedSpec.targetFlavor,
				Message:        err.Error(),
			}, err
		}
	} else if err := installBinaryFile(selectedData, targetExe); err != nil {
		return ApplyResult{
			Status:         "error",
			CurrentVersion: "v" + current,
			TargetVersion:  targetTag,
			TargetFlavor:   selectedSpec.targetFlavor,
			Message:        err.Error(),
		}, err
	}
	initialExecutable = targetExe
	msg := "update applied, restarting client"
	if selectedSpec.flavorSwitch {
		if strings.Contains(selectedSpec.assetName, "-headless") {
			msg = fmt.Sprintf("switched client to %s headless (%s), restarting", selectedSpec.targetFlavor, targetTag)
		} else {
			msg = fmt.Sprintf("switched client to %s (%s), restarting", selectedSpec.targetFlavor, targetTag)
		}
	}
	return ApplyResult{
		Status:         "updating",
		CurrentVersion: "v" + current,
		TargetVersion:  targetTag,
		TargetFlavor:   selectedSpec.targetFlavor,
		ExecutablePath: targetExe,
		Updated:        true,
		Message:        msg,
	}, nil
}

func normalizeServerBaseURL(raw string) string {
	raw = strings.TrimSpace(raw)
	if raw == "" {
		return ""
	}
	u, err := url.Parse(raw)
	if err != nil || u.Host == "" {
		return ""
	}
	scheme := strings.ToLower(u.Scheme)
	if scheme != "http" && scheme != "https" {
		return ""
	}
	return scheme + "://" + u.Host
}

func fetchSignedAssetFromServer(ctx context.Context, baseURL, assetName, current, requestedTarget string, allowSameVersion bool) (string, []byte, []byte, error) {
	client := &http.Client{Timeout: 3 * time.Minute}
	tag := strings.TrimSpace(requestedTarget)
	if tag == "" || tag == "latest" {
		latestURL := baseURL + "/api/release/latest?asset=" + url.QueryEscape(assetName)
		req, err := http.NewRequestWithContext(ctx, http.MethodGet, latestURL, nil)
		if err != nil {
			return "", nil, nil, err
		}
		req.Header.Set("User-Agent", "rdev-auto-updater")
		resp, err := client.Do(req)
		if err != nil {
			return "", nil, nil, err
		}
		body, readErr := io.ReadAll(resp.Body)
		resp.Body.Close()
		if readErr != nil {
			return "", nil, nil, readErr
		}
		if resp.StatusCode < 200 || resp.StatusCode >= 300 {
			return "", nil, nil, fmt.Errorf("server release lookup returned %s", resp.Status)
		}
		var payload struct {
			Tag string `json:"tag"`
		}
		if err := json.Unmarshal(body, &payload); err != nil || strings.TrimSpace(payload.Tag) == "" {
			return "", nil, nil, errors.New("server returned empty release tag")
		}
		tag = strings.TrimSpace(payload.Tag)
	}
	latest := normalizeVersion(tag)
	if latest == "" || latest == "dev" {
		return "", nil, nil, fmt.Errorf("invalid target release tag %q", tag)
	}
	if !allowSameVersion && !newerVersion(latest, current) {
		return "v" + latest, nil, nil, nil
	}
	if !strings.HasPrefix(tag, "v") {
		tag = "v" + latest
	}
	assetURL := baseURL + "/download-release-proxy?asset=" + url.QueryEscape(assetName) + "&tag=" + url.QueryEscape(tag)
	sigURL := baseURL + "/download-release-proxy?asset=" + url.QueryEscape(assetName+".sig") + "&tag=" + url.QueryEscape(tag)

	data, err := fetchURLValidated(ctx, client, assetURL, func(resp *http.Response, body []byte) error {
		if looksLikeHTML(resp, body) {
			return fmt.Errorf("%s returned html instead of release asset", assetURL)
		}
		if len(body) == 0 {
			return fmt.Errorf("%s returned empty release asset", assetURL)
		}
		return nil
	})
	if err != nil {
		return "", nil, nil, err
	}
	sigBody, err := fetchURLValidated(ctx, client, sigURL, nil)
	if err != nil {
		return "", nil, nil, err
	}
	sig, err := base64.StdEncoding.DecodeString(string(bytes.TrimSpace(sigBody)))
	if err != nil || len(sig) != ed25519.SignatureSize {
		return "", nil, nil, fmt.Errorf("%s returned invalid asset signature", sigURL)
	}
	return tag, data, sig, nil
}

func fetchURLValidated(ctx context.Context, client *http.Client, target string, validate func(*http.Response, []byte) error) ([]byte, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, target, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("User-Agent", "rdev-auto-updater")
	resp, err := client.Do(req)
	if err != nil {
		return nil, err
	}
	body, readErr := io.ReadAll(resp.Body)
	resp.Body.Close()
	if readErr != nil {
		return nil, readErr
	}
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return nil, fmt.Errorf("%s returned %s", target, resp.Status)
	}
	if validate != nil {
		if err := validate(resp, body); err != nil {
			return nil, err
		}
	}
	return body, nil
}

func fetchSignedAssetFromGitHub(ctx context.Context, assetName, current string, allowSameVersion bool) (string, []byte, []byte, error) {
	release, err := latestRelease(ctx)
	if err != nil {
		return "", nil, nil, err
	}
	latest := normalizeVersion(release.TagName)
	if latest == "" || (!allowSameVersion && !newerVersion(latest, current)) {
		return release.TagName, nil, nil, nil
	}
	assetURL := ""
	for _, asset := range release.Assets {
		if asset.Name == assetName {
			assetURL = asset.URL
			break
		}
	}
	if assetURL == "" {
		return "", nil, nil, fmt.Errorf("release %s asset %s not found", release.TagName, assetName)
	}
	data, err := downloadAssetWithProxies(ctx, assetURL)
	if err != nil {
		return "", nil, nil, err
	}
	sigData, err := downloadSignatureWithProxies(ctx, assetURL+".sig")
	if err != nil {
		return "", nil, nil, fmt.Errorf("release %s asset %s rejected: %w", release.TagName, assetName, err)
	}
	return release.TagName, data, sigData, nil
}

func latestRelease(ctx context.Context) (*releaseInfo, error) {
	url := "https://api.github.com/repos/" + repo + "/releases/latest"
	data, err := downloadJSONWithProxies(ctx, url)
	if err != nil {
		return nil, err
	}
	var release releaseInfo
	if err := json.Unmarshal(data, &release); err != nil {
		return nil, err
	}
	if release.TagName == "" || release.Draft || release.Prerelease {
		return nil, errors.New("no stable latest release")
	}
	return &release, nil
}

func downloadJSONWithProxies(ctx context.Context, target string) ([]byte, error) {
	return downloadWithProxies(ctx, target, func(url string, resp *http.Response, body []byte) error {
		if !json.Valid(body) {
			return fmt.Errorf("%s returned non-json response", url)
		}
		return nil
	})
}

func downloadAssetWithProxies(ctx context.Context, target string) ([]byte, error) {
	return downloadWithProxies(ctx, target, func(url string, resp *http.Response, body []byte) error {
		if looksLikeHTML(resp, body) {
			return fmt.Errorf("%s returned html instead of release asset", url)
		}
		if len(body) == 0 {
			return fmt.Errorf("%s returned empty release asset", url)
		}
		return nil
	})
}

// downloadSignatureWithProxies fetches a base64-encoded ed25519 signature and
// validates its shape; the signature itself is checked separately.
func downloadSignatureWithProxies(ctx context.Context, target string) ([]byte, error) {
	var sig []byte
	_, err := downloadWithProxies(ctx, target, func(url string, resp *http.Response, body []byte) error {
		decoded, err := base64.StdEncoding.DecodeString(string(bytes.TrimSpace(body)))
		if err != nil || len(decoded) != ed25519.SignatureSize {
			return fmt.Errorf("%s returned invalid asset signature", url)
		}
		sig = decoded
		return nil
	})
	if err != nil {
		return nil, err
	}
	return sig, nil
}

// verifyAssetSignature rejects any asset whose bytes do not match the
// detached ed25519 signature produced by scripts/sign in release CI.
func verifyAssetSignature(pub ed25519.PublicKey, data, sig []byte) error {
	if len(sig) != ed25519.SignatureSize {
		return fmt.Errorf("invalid signature length %d", len(sig))
	}
	if !ed25519.Verify(pub, data, sig) {
		return errors.New("ed25519 signature mismatch")
	}
	return nil
}

func downloadWithProxies(ctx context.Context, target string, validate func(string, *http.Response, []byte) error) ([]byte, error) {
	client := &http.Client{Timeout: 3 * time.Minute}
	var lastErr error
	for _, prefix := range proxyPrefixes() {
		url := proxiedURL(prefix, target)
		req, err := http.NewRequestWithContext(ctx, http.MethodGet, url, nil)
		if err != nil {
			lastErr = err
			continue
		}
		req.Header.Set("User-Agent", "rdev-auto-updater")
		resp, err := client.Do(req)
		if err != nil {
			lastErr = err
			continue
		}
		body, readErr := io.ReadAll(resp.Body)
		resp.Body.Close()
		if readErr != nil {
			lastErr = readErr
			continue
		}
		if resp.StatusCode < 200 || resp.StatusCode >= 300 {
			lastErr = fmt.Errorf("%s returned %s", url, resp.Status)
			continue
		}
		if validate != nil {
			if err := validate(url, resp, body); err != nil {
				lastErr = err
				continue
			}
		}
		return body, nil
	}
	if lastErr == nil {
		lastErr = errors.New("all update URLs failed")
	}
	return nil, lastErr
}

func looksLikeHTML(resp *http.Response, body []byte) bool {
	contentType := strings.ToLower(resp.Header.Get("Content-Type"))
	if strings.Contains(contentType, "text/html") {
		return true
	}
	prefix := bytes.TrimSpace(body)
	if len(prefix) > 256 {
		prefix = prefix[:256]
	}
	prefix = bytes.ToLower(prefix)
	return bytes.HasPrefix(prefix, []byte("<html")) || bytes.HasPrefix(prefix, []byte("<!doctype html")) || bytes.HasPrefix(prefix, []byte("<"))
}

func proxyPrefixes() []string {
	prefixes := []string{}
	if env := strings.TrimSpace(os.Getenv("RDEV_UPDATE_PROXY")); env != "" {
		for _, part := range strings.Split(env, ",") {
			if p := strings.TrimSpace(part); p != "" {
				prefixes = append(prefixes, p)
			}
		}
	}
	prefixes = append(prefixes, defaultProxyPrefixes...)
	seen := map[string]bool{}
	out := make([]string, 0, len(prefixes))
	for _, prefix := range prefixes {
		if seen[prefix] {
			continue
		}
		seen[prefix] = true
		// Security: only https proxy prefixes are allowed (loopback http is
		// kept for tests); a plaintext proxy could otherwise serve tampered
		// assets/signatures and defeat the download path before verification.
		if !validProxyPrefix(prefix) {
			continue
		}
		out = append(out, prefix)
	}
	return out
}

// validProxyPrefix reports whether a proxy prefix uses an acceptable scheme:
// https, or http only when targeting loopback (for local testing).
func validProxyPrefix(prefix string) bool {
	if prefix == "" {
		return true
	}
	u, err := url.Parse(prefix)
	if err != nil {
		return false
	}
	switch strings.ToLower(u.Scheme) {
	case "https":
		return true
	case "http":
		host := u.Hostname()
		if host == "localhost" {
			return true
		}
		ip := net.ParseIP(host)
		return ip != nil && ip.IsLoopback()
	default:
		return false
	}
}

func proxiedURL(prefix, target string) string {
	if prefix == "" {
		return target
	}
	if strings.Contains(prefix, "${url}") {
		return strings.ReplaceAll(prefix, "${url}", target)
	}
	return strings.TrimRight(prefix, "/") + "/" + target
}

func releaseAssetName(app string) string {
	ext := ""
	if runtime.GOOS == "windows" {
		ext = ".exe"
	}
	return fmt.Sprintf("rdev-%s-%s-%s%s", app, runtime.GOOS, runtime.GOARCH, ext)
}

func normalizeVersion(version string) string {
	version = strings.TrimSpace(version)
	if idx := strings.LastIndex(version, "/"); idx >= 0 {
		version = version[idx+1:]
	}
	version = strings.TrimPrefix(version, "v")
	if idx := strings.IndexAny(version, "-+"); idx >= 0 {
		version = version[:idx]
	}
	if version == "" || version[0] < '0' || version[0] > '9' {
		return "dev"
	}
	return version
}

func newerVersion(latest, current string) bool {
	la := versionParts(latest)
	cu := versionParts(current)
	for i := 0; i < 3; i++ {
		if la[i] != cu[i] {
			return la[i] > cu[i]
		}
	}
	return false
}

func versionParts(version string) [3]int {
	var out [3]int
	parts := strings.Split(version, ".")
	for i := 0; i < len(parts) && i < 3; i++ {
		fmt.Sscanf(parts[i], "%d", &out[i])
	}
	return out
}
