package updater

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"log"
	"net/http"
	"net/http/httptest"
	"os"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/minio/selfupdate"
)

func TestNewerVersion(t *testing.T) {
	tests := []struct {
		latest  string
		current string
		want    bool
	}{
		{"0.2.43", "0.2.42", true},
		{"0.3.0", "0.2.99", true},
		{"1.0.0", "0.9.9", true},
		{"0.2.42", "0.2.42", false},
		{"0.2.41", "0.2.42", false},
	}
	for _, tt := range tests {
		if got := newerVersion(tt.latest, tt.current); got != tt.want {
			t.Fatalf("newerVersion(%q, %q) = %v, want %v", tt.latest, tt.current, got, tt.want)
		}
	}
}

func TestNormalizeVersion(t *testing.T) {
	if got := normalizeVersion("v0.2.43"); got != "0.2.43" {
		t.Fatalf("normalize tag = %q", got)
	}
	if got := normalizeVersion("main"); got != "dev" {
		t.Fatalf("normalize branch = %q", got)
	}
	if got := normalizeVersion("0.2.43-dirty"); got != "0.2.43" {
		t.Fatalf("normalize dirty = %q", got)
	}
}

func TestReleaseAssetName(t *testing.T) {
	name := releaseAssetName("client")
	expected := "rdev-client-" + runtime.GOOS + "-" + runtime.GOARCH
	if runtime.GOOS == "windows" {
		expected += ".exe"
	}
	if name != expected {
		t.Fatalf("releaseAssetName = %q, want %q", name, expected)
	}
}

func TestLooksLikeHTML(t *testing.T) {
	resp := &http.Response{Header: http.Header{"Content-Type": []string{"text/html; charset=utf-8"}}}
	if !looksLikeHTML(resp, []byte("ok")) {
		t.Fatal("content-type html was not detected")
	}
	resp = &http.Response{Header: http.Header{"Content-Type": []string{"application/octet-stream"}}}
	if !looksLikeHTML(resp, []byte("  <!doctype html><html></html>")) {
		t.Fatal("html body was not detected")
	}
	if looksLikeHTML(resp, []byte("MZ"+strings.Repeat("x", 1024))) {
		t.Fatal("binary body was detected as html")
	}
}

func TestUpdateFailureLoggerSuppressesRepeats(t *testing.T) {
	var buf bytes.Buffer
	logger := log.New(&buf, "", 0)
	failureLog := updateFailureLogger{summaryEvery: 15 * time.Minute}
	now := time.Unix(1000, 0)

	failureLog.record(logger, errors.New("dns failed"), now)
	failureLog.record(logger, errors.New("dns failed"), now.Add(time.Minute))
	failureLog.record(logger, errors.New("dns failed"), now.Add(2*time.Minute))
	if got := strings.Count(buf.String(), "auto-update check failed"); got != 1 {
		t.Fatalf("initial repeated failures logged %d times, want 1\n%s", got, buf.String())
	}
	if strings.Contains(buf.String(), "still failing") {
		t.Fatalf("summary logged too early:\n%s", buf.String())
	}

	failureLog.record(logger, errors.New("dns failed"), now.Add(16*time.Minute))
	if !strings.Contains(buf.String(), "suppressed 3 repeated failures") {
		t.Fatalf("missing periodic summary:\n%s", buf.String())
	}
}

func TestUpdateFailureLoggerRecovered(t *testing.T) {
	var buf bytes.Buffer
	logger := log.New(&buf, "", 0)
	failureLog := updateFailureLogger{summaryEvery: 15 * time.Minute}
	now := time.Unix(1000, 0)

	failureLog.record(logger, errors.New("dns failed"), now)
	failureLog.record(logger, errors.New("dns failed"), now.Add(time.Minute))
	failureLog.recovered(logger)
	if !strings.Contains(buf.String(), "recovered; suppressed 1 repeated failures") {
		t.Fatalf("missing recovery summary:\n%s", buf.String())
	}
}

func TestProxiedURL(t *testing.T) {
	target := "https://github.com/icepie/rdev/releases/download/v0.2.43/rdev-client-linux-amd64"
	if got := proxiedURL("", target); got != target {
		t.Fatalf("direct URL = %q", got)
	}
	if got := proxiedURL("https://gh-proxy.com/", target); got != "https://gh-proxy.com/"+target {
		t.Fatalf("proxy prefix URL = %q", got)
	}
	if got := proxiedURL("http://proxy/?url=${url}", target); got != "http://proxy/?url="+target {
		t.Fatalf("proxy template URL = %q", got)
	}
}

func TestVerifyAssetSignature(t *testing.T) {
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	payload := []byte("release asset bytes")
	sig := ed25519.Sign(priv, payload)

	if err := verifyAssetSignature(pub, payload, sig); err != nil {
		t.Fatalf("valid signature rejected: %v", err)
	}

	tampered := append([]byte(nil), payload...)
	tampered[0] ^= 0xff
	if err := verifyAssetSignature(pub, tampered, sig); err == nil {
		t.Fatal("tampered asset accepted")
	}

	_, otherPriv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	wrongSig := ed25519.Sign(otherPriv, payload)
	if err := verifyAssetSignature(pub, payload, wrongSig); err == nil {
		t.Fatal("signature from wrong key accepted")
	}

	if err := verifyAssetSignature(pub, payload, sig[:32]); err == nil {
		t.Fatal("truncated signature accepted")
	}
}

func TestValidProxyPrefix(t *testing.T) {
	allowed := []string{
		"",
		"https://gh-proxy.com/",
		"https://proxy.example/?url=${url}",
		"http://127.0.0.1:8080/",
		"http://localhost:8080/",
		"http://[::1]:8080/",
	}
	for _, prefix := range allowed {
		if !validProxyPrefix(prefix) {
			t.Errorf("validProxyPrefix(%q) = false, want true", prefix)
		}
	}
	rejected := []string{
		"http://evil.example/",
		"http://proxy/?url=${url}",
		"http://192.168.1.1/",
		"ftp://proxy.example/",
		"gh-proxy.com/",
	}
	for _, prefix := range rejected {
		if validProxyPrefix(prefix) {
			t.Errorf("validProxyPrefix(%q) = true, want false", prefix)
		}
	}
}

func TestProxyPrefixesFiltersInsecure(t *testing.T) {
	t.Setenv("RDEV_UPDATE_PROXY", "http://evil.example/,https://good.example/,https://good.example/")
	prefixes := proxyPrefixes()
	for _, prefix := range prefixes {
		if strings.HasPrefix(prefix, "http://") && !validProxyPrefix(prefix) {
			t.Fatalf("insecure prefix kept: %q", prefix)
		}
	}
	found := false
	for _, prefix := range prefixes {
		if prefix == "https://good.example/" {
			found = true
		}
	}
	if !found {
		t.Fatalf("https prefix dropped: %v", prefixes)
	}
}

func TestCleanSelfExecutablePath(t *testing.T) {
	cases := []struct {
		in   string
		want string
	}{
		{
			in:   "/var/tmp/rdev-run.zCm9SMUG/rdev-client-linux-amd64",
			want: "/var/tmp/rdev-run.zCm9SMUG/rdev-client-linux-amd64",
		},
		{
			in:   "/var/tmp/rdev-run.zCm9SMUG/.rdev-client-linux-amd64.old",
			want: "/var/tmp/rdev-run.zCm9SMUG/rdev-client-linux-amd64",
		},
		{
			in:   "/var/tmp/rdev-run.zCm9SMUG/.rdev-client-linux-amd64.old (deleted)",
			want: "/var/tmp/rdev-run.zCm9SMUG/rdev-client-linux-amd64",
		},
		{
			in:   "/var/tmp/rdev-run.zCm9SMUG/..rdev-client-linux-amd64.old.old",
			want: "/var/tmp/rdev-run.zCm9SMUG/rdev-client-linux-amd64",
		},
		{
			in:   "/usr/local/bin/rdev-client (deleted)",
			want: "/usr/local/bin/rdev-client",
		},
	}
	for _, tc := range cases {
		if got := cleanSelfExecutablePath(tc.in); got != tc.want {
			t.Errorf("cleanSelfExecutablePath(%q) = %q, want %q", tc.in, got, tc.want)
		}
	}
}

func TestRepeatedSelfUpdateWithExplicitTargetPath(t *testing.T) {
	dir := t.TempDir()
	target := dir + "/rdev-client-linux-amd64"
	if err := os.WriteFile(target, []byte("v1"), 0o755); err != nil {
		t.Fatal(err)
	}
	for _, body := range []string{"v2", "v3"} {
		if err := selfupdate.Apply(strings.NewReader(body), selfupdate.Options{TargetPath: target}); err != nil {
			t.Fatalf("Apply(%s) failed: %v", body, err)
		}
		got, err := os.ReadFile(target)
		if err != nil {
			t.Fatalf("read target after %s: %v", body, err)
		}
		if string(got) != body {
			t.Fatalf("target content = %q, want %q", string(got), body)
		}
	}
}

func TestServerOnlyAutoUpdateUsesServerAndNeverFallsBackToGitHub(t *testing.T) {
	var hits int
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		hits++
		if r.URL.Path == "/api/release/latest" {
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"tag":"v0.2.100"}`))
			return
		}
		http.NotFound(w, r)
	}))
	defer srv.Close()

	res, err := CheckAndApplyWithOptions(context.Background(), Config{
		Version: "0.2.100",
		ServerURLFunc: func() (string, bool) {
			return srv.URL, true
		},
	}, Options{ServerBaseURL: srv.URL, ServerOnly: true})
	if err != nil {
		t.Fatalf("CheckAndApplyWithOptions up-to-date failed: %v", err)
	}
	if hits == 0 {
		t.Fatalf("expected server /api/release/latest hit, got 0")
	}
	if res.Status != "up_to_date" || res.TargetVersion != "v0.2.100" {
		t.Fatalf("unexpected result: %+v", res)
	}

	// Periodic CheckAndApply should pick up ServerURLFunc()
	updated, err := CheckAndApply(context.Background(), Config{
		Version: "0.2.100",
		ServerURLFunc: func() (string, bool) {
			return srv.URL, true
		},
	})
	if err != nil || updated {
		t.Fatalf("CheckAndApply periodic server check: updated=%v err=%v", updated, err)
	}

	// Failing server with ServerOnly=true must error without falling back to GitHub
	failSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.Error(w, "unavailable", http.StatusServiceUnavailable)
	}))
	defer failSrv.Close()
	if _, err := CheckAndApplyWithOptions(context.Background(), Config{Version: "0.2.100"}, Options{
		ServerBaseURL: failSrv.URL,
		ServerOnly:    true,
	}); err == nil {
		t.Fatalf("expected error when ServerOnly=true and server returns 503")
	}
	if _, err := CheckAndApplyWithOptions(context.Background(), Config{Version: "0.2.100"}, Options{
		ServerBaseURL: "",
		ServerOnly:    true,
	}); err == nil {
		t.Fatalf("expected error when ServerOnly=true and ServerBaseURL is empty")
	}
}
