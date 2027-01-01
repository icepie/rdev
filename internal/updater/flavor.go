package updater

import (
	"archive/tar"
	"archive/zip"
	"bytes"
	"compress/gzip"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"

	"github.com/minio/selfupdate"
)

// NormalizeFlavor maps client flavor aliases ("rs", "native", etc.) to
// canonical values ("go", "rust", "nx"). Empty input returns "".
// Unknown non-empty values return an error.
func NormalizeFlavor(raw string) (string, error) {
	switch strings.ToLower(strings.TrimSpace(raw)) {
	case "":
		return "", nil
	case "go", "client":
		return "go", nil
	case "rust", "rs":
		return "rust", nil
	case "nx", "native", "tailremote":
		return "nx", nil
	default:
		return "", fmt.Errorf("unsupported client flavor %q", raw)
	}
}

type targetAssetSpec struct {
	assetName    string
	isArchive    bool
	flavorSwitch bool
	targetFlavor string
}

func resolveTargetAsset(app, requestedFlavor string) (targetAssetSpec, error) {
	flavor, err := NormalizeFlavor(requestedFlavor)
	if err != nil {
		return targetAssetSpec{}, err
	}
	if app == "" {
		app = "client"
	}
	if flavor == "" || (flavor == "go" && app == "client") {
		return targetAssetSpec{
			assetName:    releaseAssetName(app),
			isArchive:    false,
			flavorSwitch: false,
			targetFlavor: "go",
		}, nil
	}
	if app != "client" {
		return targetAssetSpec{}, fmt.Errorf("flavor switching is only supported for client binaries, not %q", app)
	}

	switch flavor {
	case "rust":
		asset, err := rustReleaseAssetName(runtime.GOOS, runtime.GOARCH)
		if err != nil {
			return targetAssetSpec{}, err
		}
		return targetAssetSpec{
			assetName:    asset,
			isArchive:    true,
			flavorSwitch: true,
			targetFlavor: "rust",
		}, nil
	case "nx":
		asset, err := nxReleaseAssetName(runtime.GOOS, runtime.GOARCH)
		if err != nil {
			return targetAssetSpec{}, err
		}
		if err := checkNXPrerequisites(runtime.GOOS); err != nil {
			return targetAssetSpec{}, err
		}
		return targetAssetSpec{
			assetName:    asset,
			isArchive:    false,
			flavorSwitch: true,
			targetFlavor: "nx",
		}, nil
	default:
		return targetAssetSpec{}, fmt.Errorf("unsupported client flavor %q", flavor)
	}
}

type linuxLibcInfo struct {
	isMusl bool
	major  int
	minor  int
	known  bool
}

var detectLinuxLibc = defaultDetectLinuxLibc

func defaultDetectLinuxLibc() linuxLibcInfo {
	if runtime.GOOS != "linux" {
		return linuxLibcInfo{}
	}
	if data, err := os.ReadFile("/etc/os-release"); err == nil {
		for _, line := range strings.Split(string(data), "\n") {
			trimmed := strings.TrimSpace(line)
			if trimmed == "ID=arch" || trimmed == `ID="arch"` {
				return linuxLibcInfo{major: 2, minor: 41, known: true}
			}
			if trimmed == "ID=alpine" || trimmed == `ID="alpine"` || trimmed == "ID=openwrt" || trimmed == `ID="openwrt"` {
				return linuxLibcInfo{isMusl: true, known: true}
			}
		}
	}
	if out, err := exec.Command("getconf", "GNU_LIBC_VERSION").CombinedOutput(); err == nil {
		if maj, min, ok := parseGlibcVersion(string(out)); ok {
			return linuxLibcInfo{major: maj, minor: min, known: true}
		}
	}
	if out, err := exec.Command("ldd", "--version").CombinedOutput(); err == nil {
		text := string(out)
		if strings.Contains(strings.ToLower(text), "musl") {
			return linuxLibcInfo{isMusl: true, known: true}
		}
		if firstLine, _, _ := strings.Cut(text, "\n"); firstLine != "" {
			if maj, min, ok := parseGlibcVersion(firstLine); ok {
				return linuxLibcInfo{major: maj, minor: min, known: true}
			}
		}
	}
	return linuxLibcInfo{}
}

func parseGlibcVersion(s string) (int, int, bool) {
	fields := strings.Fields(s)
	for i := len(fields) - 1; i >= 0; i-- {
		parts := strings.Split(fields[i], ".")
		if len(parts) < 2 {
			continue
		}
		maj, err1 := strconv.Atoi(parts[0])
		min, err2 := strconv.Atoi(parts[1])
		if err1 == nil && err2 == nil && maj > 0 {
			return maj, min, true
		}
	}
	return 0, 0, false
}

func linuxRustAssetSuffix(arch string, libc linuxLibcInfo) (string, error) {
	if libc.isMusl {
		return "", errors.New("Rust client requires glibc and is unsupported on musl Linux (e.g. OpenWrt/Alpine)")
	}
	if !libc.known {
		return "-debian11", nil
	}
	if libc.major < 2 || (libc.major == 2 && libc.minor < 28) {
		if arch == "amd64" {
			return "-centos7", nil
		}
		return "-centos8", nil
	}
	if libc.major == 2 && libc.minor < 31 {
		return "-centos8", nil
	}
	if libc.major == 2 && libc.minor < 36 {
		return "-debian11", nil
	}
	if libc.major == 2 && libc.minor < 41 {
		return "-debian12", nil
	}
	return "", nil
}

func rustReleaseAssetName(goos, goarch string) (string, error) {
	switch goos {
	case "linux":
		if goarch != "amd64" && goarch != "arm64" {
			return "", fmt.Errorf("Rust client is not published for linux/%s", goarch)
		}
		suffix, err := linuxRustAssetSuffix(goarch, detectLinuxLibc())
		if err != nil {
			return "", err
		}
		return fmt.Sprintf("rdev-client-rs-linux-%s%s.tar.gz", goarch, suffix), nil
	case "darwin":
		if goarch != "amd64" && goarch != "arm64" {
			return "", fmt.Errorf("Rust client is not published for darwin/%s", goarch)
		}
		return fmt.Sprintf("rdev-client-rs-darwin-%s.tar.gz", goarch), nil
	case "windows":
		if goarch != "amd64" && goarch != "arm64" {
			return "", fmt.Errorf("Rust client is not published for windows/%s", goarch)
		}
		return fmt.Sprintf("rdev-client-rs-windows-%s.zip", goarch), nil
	default:
		return "", fmt.Errorf("Rust client is not supported on %s/%s", goos, goarch)
	}
}

func nxReleaseAssetName(goos, goarch string) (string, error) {
	switch {
	case goos == "linux" && goarch == "amd64":
		libc := detectLinuxLibc()
		if libc.isMusl {
			return "", errors.New("NX client requires glibc >= 2.31 and is unsupported on musl Linux")
		}
		if libc.known && (libc.major < 2 || (libc.major == 2 && libc.minor < 31)) {
			return "", fmt.Errorf("NX client requires glibc >= 2.31 (detected %d.%d)", libc.major, libc.minor)
		}
		return "rdev-native-linux-amd64", nil
	case goos == "darwin" && goarch == "arm64":
		return "rdev-native-darwin-arm64", nil
	case goos == "windows" && goarch == "amd64":
		return "rdev-native-windows-amd64.exe", nil
	default:
		return "", fmt.Errorf("NX client is not published for %s/%s", goos, goarch)
	}
}

func checkNXPrerequisites(goos string) error {
	if goos == "linux" {
		return nil
	}
	if strings.TrimSpace(os.Getenv("NX_LOCAL_KEY")) != "" || strings.TrimSpace(os.Getenv("TAILREMOTE_LOCAL_KEY")) != "" {
		return nil
	}
	if goos == "darwin" {
		if home, err := os.UserHomeDir(); err == nil && home != "" {
			keyPath := filepath.Join(home, "Library", "Application Support", "TailRemote", "local.key")
			if raw, err := os.ReadFile(keyPath); err == nil && strings.TrimSpace(string(raw)) != "" {
				return nil
			}
		}
		return errors.New("switching to NX on macOS requires TailRemote/local.key or NX_LOCAL_KEY to be configured first")
	}
	if goos == "windows" {
		return errors.New("switching to NX on Windows requires NX_LOCAL_KEY (and rdev-client-nx-host.exe) to be configured first")
	}
	return nil
}

func packageDirName(assetName string) string {
	s := strings.TrimSuffix(assetName, ".tar.gz")
	s = strings.TrimSuffix(s, ".zip")
	return s
}

func rustBinaryName(goos string) string {
	if goos == "windows" {
		return "rdev-client-rs.exe"
	}
	return "rdev-client-rs"
}

// applyExtractedRustArchive extracts the signed Rust client archive (.tar.gz or
// .zip), installs sibling runtime files (e.g. Windows DLLs or macOS Frameworks)
// into filepath.Dir(targetExe), and atomically replaces targetExe with the
// extracted rdev-client-rs binary.
func applyExtractedRustArchive(assetName string, archiveBytes []byte, targetExe string) error {
	pkgDir := packageDirName(assetName)
	binName := rustBinaryName(runtime.GOOS)
	destDir := filepath.Dir(targetExe)

	var binBytes []byte
	installSibling := func(rel string, r io.Reader, mode os.FileMode) error {
		clean := path.Clean(strings.TrimPrefix(strings.ReplaceAll(rel, "\\", "/"), "./"))
		if clean == "." || clean == "" || strings.HasPrefix(clean, "/") || strings.HasPrefix(clean, "../") || strings.Contains(clean, "/../") {
			return fmt.Errorf("unsafe archive entry path %q", rel)
		}
		sub := strings.TrimPrefix(clean, pkgDir+"/")
		if sub == clean || sub == "" {
			return nil
		}
		if sub == binName {
			b, err := io.ReadAll(r)
			if err != nil {
				return err
			}
			binBytes = b
			return nil
		}
		if sub == "VERSION.txt" || sub == "BUILD_INFO.txt" {
			return nil
		}
		targetPath := filepath.Join(destDir, filepath.FromSlash(sub))
		relCheck, err := filepath.Rel(destDir, targetPath)
		if err != nil || strings.HasPrefix(relCheck, "..") || filepath.IsAbs(relCheck) {
			return fmt.Errorf("unsafe sibling path %q", sub)
		}
		if err := os.MkdirAll(filepath.Dir(targetPath), 0o755); err != nil {
			return err
		}
		tmpPath := targetPath + ".rdev-tmp"
		f, err := os.OpenFile(tmpPath, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, mode)
		if err != nil {
			return err
		}
		_, copyErr := io.Copy(f, r)
		closeErr := f.Close()
		if copyErr != nil {
			_ = os.Remove(tmpPath)
			return copyErr
		}
		if closeErr != nil {
			_ = os.Remove(tmpPath)
			return closeErr
		}
		if err := os.Rename(tmpPath, targetPath); err != nil {
			_ = os.Remove(tmpPath)
			return err
		}
		return nil
	}

	if strings.HasSuffix(assetName, ".tar.gz") {
		gz, err := gzip.NewReader(bytes.NewReader(archiveBytes))
		if err != nil {
			return fmt.Errorf("open gzip archive: %w", err)
		}
		defer gz.Close()
		tr := tar.NewReader(gz)
		for {
			hdr, err := tr.Next()
			if errors.Is(err, io.EOF) {
				break
			}
			if err != nil {
				return fmt.Errorf("read tar archive: %w", err)
			}
			if hdr.Typeflag != tar.TypeReg {
				continue
			}
			mode := os.FileMode(hdr.Mode) & 0o777
			if mode == 0 {
				mode = 0o644
			}
			if err := installSibling(hdr.Name, tr, mode); err != nil {
				return err
			}
		}
	} else if strings.HasSuffix(assetName, ".zip") {
		zr, err := zip.NewReader(bytes.NewReader(archiveBytes), int64(len(archiveBytes)))
		if err != nil {
			return fmt.Errorf("open zip archive: %w", err)
		}
		for _, f := range zr.File {
			if f.FileInfo().IsDir() {
				continue
			}
			rc, err := f.Open()
			if err != nil {
				return fmt.Errorf("open zip entry %s: %w", f.Name, err)
			}
			mode := f.Mode() & 0o777
			if mode == 0 {
				mode = 0o644
			}
			err = installSibling(f.Name, rc, mode)
			_ = rc.Close()
			if err != nil {
				return err
			}
		}
	} else {
		return fmt.Errorf("unsupported archive format for %s", assetName)
	}

	if len(binBytes) == 0 {
		return fmt.Errorf("binary %s/%s not found in %s", pkgDir, binName, assetName)
	}
	if err := selfupdate.Apply(bytes.NewReader(binBytes), selfupdate.Options{TargetPath: targetExe}); err != nil {
		if rollbackErr := selfupdate.RollbackError(err); rollbackErr != nil {
			return fmt.Errorf("apply update failed: %w; rollback failed: %v", err, rollbackErr)
		}
		return err
	}
	return nil
}
