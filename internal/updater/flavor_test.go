package updater

import (
	"archive/tar"
	"archive/zip"
	"bytes"
	"compress/gzip"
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
