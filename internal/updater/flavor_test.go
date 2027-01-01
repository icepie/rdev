package updater

import (
	"archive/tar"
	"archive/zip"
	"bytes"
	"compress/gzip"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"encoding/base64"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func TestNormalizeFlavor(t *testing.T) {
	cases := []struct {
		in      string
		want    string
		wantErr bool
	}{
		{"", "", false},
		{"go", "go", false},
		{"client", "go", false},
		{"rust", "rust", false},
		{"RS", "rust", false},
		{"nx", "nx", false},
		{"native", "nx", false},
		{"tailremote", "nx", false},
		{"python", "", true},
	}
	for _, tc := range cases {
		got, err := NormalizeFlavor(tc.in)
		if (err != nil) != tc.wantErr {
			t.Fatalf("NormalizeFlavor(%q) err=%v wantErr=%v", tc.in, err, tc.wantErr)
		}
		if got != tc.want {
			t.Fatalf("NormalizeFlavor(%q) = %q, want %q", tc.in, got, tc.want)
		}
	}
}

func TestLinuxRustAssetSuffixAndMuslGuard(t *testing.T) {
	if _, err := linuxRustAssetSuffix("amd64", linuxLibcInfo{isMusl: true, known: true}); err == nil {
		t.Fatal("expected musl Linux to be rejected for Rust client")
	}
	cases := []struct {
		arch string
		libc linuxLibcInfo
		want string
	}{
		{"amd64", linuxLibcInfo{major: 2, minor: 17, known: true}, "-centos7"},
		{"arm64", linuxLibcInfo{major: 2, minor: 17, known: true}, "-centos8"},
		{"amd64", linuxLibcInfo{major: 2, minor: 28, known: true}, "-centos8"},
		{"amd64", linuxLibcInfo{major: 2, minor: 31, known: true}, "-debian11"},
		{"amd64", linuxLibcInfo{major: 2, minor: 36, known: true}, "-debian12"},
		{"amd64", linuxLibcInfo{major: 2, minor: 41, known: true}, ""},
		{"amd64", linuxLibcInfo{known: false}, "-debian11"},
	}
	for _, tc := range cases {
		got, err := linuxRustAssetSuffix(tc.arch, tc.libc)
		if err != nil {
			t.Fatalf("linuxRustAssetSuffix(%s, %+v) err=%v", tc.arch, tc.libc, err)
		}
		if got != tc.want {
			t.Fatalf("linuxRustAssetSuffix(%s, %+v) = %q, want %q", tc.arch, tc.libc, got, tc.want)
		}
	}
}

func TestNXReleaseAssetName(t *testing.T) {
	orig := detectLinuxLibc
	defer func() { detectLinuxLibc = orig }()

	detectLinuxLibc = func() linuxLibcInfo { return linuxLibcInfo{major: 2, minor: 36, known: true} }
	if got, err := nxReleaseAssetName("linux", "amd64"); err != nil || got != "rdev-native-linux-amd64" {
		t.Fatalf("linux/amd64 = (%q, %v)", got, err)
	}
	if _, err := nxReleaseAssetName("linux", "arm64"); err == nil {
		t.Fatal("expected linux/arm64 NX to fail")
	}
	if got, err := nxReleaseAssetName("darwin", "arm64"); err != nil || got != "rdev-native-darwin-arm64" {
		t.Fatalf("darwin/arm64 = (%q, %v)", got, err)
	}
	if got, err := nxReleaseAssetName("windows", "amd64"); err != nil || got != "rdev-native-windows-amd64.exe" {
		t.Fatalf("windows/amd64 = (%q, %v)", got, err)
	}

	detectLinuxLibc = func() linuxLibcInfo { return linuxLibcInfo{major: 2, minor: 28, known: true} }
	if _, err := nxReleaseAssetName("linux", "amd64"); err == nil {
		t.Fatal("expected glibc 2.28 NX linux to fail")
	}

	detectLinuxLibc = func() linuxLibcInfo { return linuxLibcInfo{isMusl: true, known: true} }
	if _, err := nxReleaseAssetName("linux", "amd64"); err == nil {
		t.Fatal("expected musl NX linux to fail")
	}
}

func TestApplyExtractedRustArchiveTarGzAndZip(t *testing.T) {
	binName := rustBinaryName(runtime.GOOS)

	// 1. tar.gz with binary + sibling runtime file + metadata skipped
	t.Run("targz", func(t *testing.T) {
		dir := t.TempDir()
		exePath := filepath.Join(dir, "rdev-client")
		if err := os.WriteFile(exePath, []byte("old-go-binary"), 0o755); err != nil {
			t.Fatal(err)
		}
		var buf bytes.Buffer
		gz := gzip.NewWriter(&buf)
		tw := tar.NewWriter(gz)
		writeEntry := func(name, content string, mode int64) {
			hdr := &tar.Header{Name: name, Mode: mode, Size: int64(len(content)), Typeflag: tar.TypeReg}
			if err := tw.WriteHeader(hdr); err != nil {
				t.Fatal(err)
			}
			if _, err := tw.Write([]byte(content)); err != nil {
				t.Fatal(err)
			}
		}
		writeEntry("rdev-client-rs-linux-amd64/"+binName, "new-rust-binary", 0o755)
		writeEntry("rdev-client-rs-linux-amd64/Frameworks/libtest.dylib", "dylib-bytes", 0o644)
		writeEntry("rdev-client-rs-linux-amd64/VERSION.txt", "v0.2.204", 0o644)
		if err := tw.Close(); err != nil {
			t.Fatal(err)
		}
		if err := gz.Close(); err != nil {
			t.Fatal(err)
		}

		if err := applyExtractedRustArchive("rdev-client-rs-linux-amd64.tar.gz", buf.Bytes(), exePath); err != nil {
			t.Fatalf("applyExtractedRustArchive(tar.gz) failed: %v", err)
		}
		gotBin, err := os.ReadFile(exePath)
		if err != nil || string(gotBin) != "new-rust-binary" {
			t.Fatalf("exe content = %q, err=%v", gotBin, err)
		}
		gotLib, err := os.ReadFile(filepath.Join(dir, "Frameworks", "libtest.dylib"))
		if err != nil || string(gotLib) != "dylib-bytes" {
			t.Fatalf("sibling lib = %q, err=%v", gotLib, err)
		}
		if _, err := os.Stat(filepath.Join(dir, "VERSION.txt")); !os.IsNotExist(err) {
			t.Fatal("VERSION.txt should not be copied into executable dir")
		}
	})

	// 2. zip rejects path traversal
	t.Run("zip-traversal-rejected", func(t *testing.T) {
		dir := t.TempDir()
		exePath := filepath.Join(dir, "rdev-client")
		if err := os.WriteFile(exePath, []byte("old-go-binary"), 0o755); err != nil {
			t.Fatal(err)
		}
		var buf bytes.Buffer
		zw := zip.NewWriter(&buf)
		w, err := zw.Create("rdev-client-rs-windows-amd64/../../evil.dll")
		if err != nil {
			t.Fatal(err)
		}
		_, _ = w.Write([]byte("pwn"))
		if err := zw.Close(); err != nil {
			t.Fatal(err)
		}
		err = applyExtractedRustArchive("rdev-client-rs-windows-amd64.zip", buf.Bytes(), exePath)
		if err == nil || !strings.Contains(err.Error(), "unsafe") {
			t.Fatalf("expected path traversal rejection, got %v", err)
		}
	})
}

func TestLinuxRustFallbackChainEndsInHeadless(t *testing.T) {
	suffixes, err := linuxRustAssetSuffixes("amd64", linuxLibcInfo{major: 2, minor: 36, known: true})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	want := []string{"-debian12", "-debian11", "-centos8", "-centos7", "-headless"}
	if strings.Join(suffixes, ",") != strings.Join(want, ",") {
		t.Fatalf("suffixes = %v, want %v", suffixes, want)
	}
	armSuffixes, err := linuxRustAssetSuffixes("arm64", linuxLibcInfo{major: 2, minor: 41, known: true})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	wantArm := []string{"", "-debian12", "-debian11", "-centos8", "-headless"}
	if strings.Join(armSuffixes, ",") != strings.Join(wantArm, ",") {
		t.Fatalf("arm suffixes = %v, want %v", armSuffixes, wantArm)
	}
}

func TestPreflightFailurePreventsOverwriteAndFallsBackToHeadless(t *testing.T) {
	if runtime.GOOS != "linux" {
		t.Skip("linux-specific fallback test")
	}

	makeTarGz := func(pkgDir, script string) []byte {
		var buf bytes.Buffer
		gz := gzip.NewWriter(&buf)
		tw := tar.NewWriter(gz)
		hdr := &tar.Header{
			Name:     pkgDir + "/rdev-client-rs",
			Mode:     0o755,
			Size:     int64(len(script)),
			Typeflag: tar.TypeReg,
		}
		if err := tw.WriteHeader(hdr); err != nil {
			t.Fatal(err)
		}
		if _, err := tw.Write([]byte(script)); err != nil {
			t.Fatal(err)
		}
		_ = tw.Close()
		_ = gz.Close()
		return buf.Bytes()
	}

	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	origPub := updatePublicKey
	origLibc := detectLinuxLibc
	origExe := initialExecutable
	defer func() {
		updatePublicKey = origPub
		detectLinuxLibc = origLibc
		initialExecutable = origExe
	}()
	updatePublicKey = pub
	detectLinuxLibc = func() linuxLibcInfo { return linuxLibcInfo{major: 2, minor: 36, known: true} }

	dir := t.TempDir()
	fakeExe := filepath.Join(dir, "rdev-client")
	if err := os.WriteFile(fakeExe, []byte("original-go-binary"), 0o755); err != nil {
		t.Fatal(err)
	}
	initialExecutable = fakeExe

	arch := runtime.GOARCH
	brokenAsset := "rdev-client-rs-linux-" + arch + "-debian12.tar.gz"
	headlessAsset := "rdev-client-rs-linux-" + arch + "-headless.tar.gz"
	brokenTar := makeTarGz(packageDirName(brokenAsset), "#!/bin/sh\necho 'error while loading shared libraries: libX11.so.6' >&2\nexit 127\n")
	goodTar := makeTarGz(packageDirName(headlessAsset), "#!/bin/sh\necho 'v0.2.205'\nexit 0\n")

	sign := func(b []byte) []byte {
		return []byte(base64.StdEncoding.EncodeToString(ed25519.Sign(priv, b)))
	}

	serveHeadless := false
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/api/release/latest":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"tag":"v0.2.205"}`))
		case "/download-release-proxy":
			asset := r.URL.Query().Get("asset")
			switch asset {
			case brokenAsset:
				_, _ = w.Write(brokenTar)
			case brokenAsset + ".sig":
				_, _ = w.Write(sign(brokenTar))
			case headlessAsset:
				if !serveHeadless {
					http.NotFound(w, r)
					return
				}
				_, _ = w.Write(goodTar)
			case headlessAsset + ".sig":
				if !serveHeadless {
					http.NotFound(w, r)
					return
				}
				_, _ = w.Write(sign(goodTar))
			default:
				http.NotFound(w, r)
			}
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	// Case 1: only broken desktop asset exists -> preflight fails, original exe UNTOUCHED!
	res, err := CheckAndApplyWithOptions(context.Background(), Config{App: "client", Version: "0.2.204"}, Options{
		TargetVersion: "v0.2.205",
		TargetFlavor:  "rust",
		ServerBaseURL: srv.URL,
		ServerOnly:    true,
	})
	if err == nil || res.Updated {
		t.Fatalf("expected preflight failure, got res=%+v err=%v", res, err)
	}
	if !strings.Contains(err.Error(), "libX11.so.6") {
		t.Fatalf("expected stderr error mentioning libX11.so.6, got: %v", err)
	}
	got, _ := os.ReadFile(fakeExe)
	if string(got) != "original-go-binary" {
		t.Fatalf("original executable was modified after preflight failure: %q", string(got))
	}

	// Case 2: headless asset also exists -> skips broken desktop build and installs headless!
	serveHeadless = true
	res, err = CheckAndApplyWithOptions(context.Background(), Config{App: "client", Version: "0.2.204"}, Options{
		TargetVersion: "v0.2.205",
		TargetFlavor:  "rust",
		ServerBaseURL: srv.URL,
		ServerOnly:    true,
	})
	if err != nil || !res.Updated {
		t.Fatalf("expected headless fallback to succeed, got res=%+v err=%v", res, err)
	}
	if !strings.Contains(res.Message, "headless") {
		t.Fatalf("expected headless note in message, got %q", res.Message)
	}
	got, _ = os.ReadFile(fakeExe)
	if !strings.Contains(string(got), "v0.2.205") {
		t.Fatalf("expected headless script installed, got %q", string(got))
	}
}
