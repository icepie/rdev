package updater

import (
	"archive/tar"
	"archive/zip"
	"bytes"
	"compress/gzip"
	"context"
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
	"time"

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
	specs, err := resolveTargetAssets(app, requestedFlavor)
	if err != nil {
		return targetAssetSpec{}, err
	}
	return specs[0], nil
}

func resolveTargetAssets(app, requestedFlavor string) ([]targetAssetSpec, error) {
	flavor, err := NormalizeFlavor(requestedFlavor)
	if err != nil {
		return nil, err
	}
	if app == "" {
		app = "client"
	}
	if flavor == "" || (flavor == "go" && app == "client") {
		return []targetAssetSpec{{
			assetName:    releaseAssetName(app),
			isArchive:    false,
			flavorSwitch: false,
			targetFlavor: "go",
		}}, nil
	}
	if app != "client" {
		return nil, fmt.Errorf("flavor switching is only supported for client binaries, not %q", app)
	}

	switch flavor {
	case "rust":
		assets, err := rustReleaseAssetCandidates(runtime.GOOS, runtime.GOARCH)
		if err != nil {
			return nil, err
		}
		specs := make([]targetAssetSpec, 0, len(assets))
		for _, asset := range assets {
			specs = append(specs, targetAssetSpec{
				assetName:    asset,
				isArchive:    true,
				flavorSwitch: true,
				targetFlavor: "rust",
			})
		}
		return specs, nil
	case "nx":
		asset, err := nxReleaseAssetName(runtime.GOOS, runtime.GOARCH)
		if err != nil {
			return nil, err
		}
		if err := checkNXPrerequisites(runtime.GOOS); err != nil {
			return nil, err
		}
		return []targetAssetSpec{{
			assetName:    asset,
			isArchive:    false,
			flavorSwitch: true,
			targetFlavor: "nx",
		}}, nil
	default:
		return nil, fmt.Errorf("unsupported client flavor %q", flavor)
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
	suffixes, err := linuxRustAssetSuffixes(arch, libc)
	if err != nil {
		return "", err
	}
	return suffixes[0], nil
}

func linuxRustAssetSuffixes(arch string, libc linuxLibcInfo) ([]string, error) {
	if libc.isMusl {
		return nil, errors.New("Rust client requires glibc and is unsupported on musl Linux (e.g. OpenWrt/Alpine)")
	}
	var chain []string
	if !libc.known {
		if arch == "amd64" {
			chain = []string{"-debian11", "-centos8", "-centos7", "-headless"}
		} else {
			chain = []string{"-debian11", "-centos8", "-headless"}
		}
		return chain, nil
	}
	if libc.major < 2 || (libc.major == 2 && libc.minor < 28) {
		if arch == "amd64" {
			return []string{"-centos7", "-headless"}, nil
		}
		return []string{"-centos8", "-headless"}, nil
	}
	if libc.major == 2 && libc.minor < 31 {
		if arch == "amd64" {
			return []string{"-centos8", "-centos7", "-headless"}, nil
		}
		return []string{"-centos8", "-headless"}, nil
	}
	if libc.major == 2 && libc.minor < 36 {
		if arch == "amd64" {
			return []string{"-debian11", "-centos8", "-centos7", "-headless"}, nil
		}
		return []string{"-debian11", "-centos8", "-headless"}, nil
	}
	if libc.major == 2 && libc.minor < 41 {
		if arch == "amd64" {
			return []string{"-debian12", "-debian11", "-centos8", "-centos7", "-headless"}, nil
		}
		return []string{"-debian12", "-debian11", "-centos8", "-headless"}, nil
	}
	if arch == "amd64" {
		return []string{"", "-debian12", "-debian11", "-centos8", "-centos7", "-headless"}, nil
	}
	return []string{"", "-debian12", "-debian11", "-centos8", "-headless"}, nil
}

func rustReleaseAssetName(goos, goarch string) (string, error) {
	candidates, err := rustReleaseAssetCandidates(goos, goarch)
	if err != nil {
		return "", err
	}
	return candidates[0], nil
}

func rustReleaseAssetCandidates(goos, goarch string) ([]string, error) {
	switch goos {
	case "linux":
		if goarch != "amd64" && goarch != "arm64" {
			return nil, fmt.Errorf("Rust client is not published for linux/%s", goarch)
		}
		suffixes, err := linuxRustAssetSuffixes(goarch, detectLinuxLibc())
		if err != nil {
			return nil, err
		}
		out := make([]string, 0, len(suffixes))
		for _, suffix := range suffixes {
			out = append(out, fmt.Sprintf("rdev-client-rs-linux-%s%s.tar.gz", goarch, suffix))
		}
		return out, nil
	case "darwin":
		if goarch != "amd64" && goarch != "arm64" {
			return nil, fmt.Errorf("Rust client is not published for darwin/%s", goarch)
		}
		return []string{fmt.Sprintf("rdev-client-rs-darwin-%s.tar.gz", goarch)}, nil
	case "windows":
		if goarch != "amd64" && goarch != "arm64" {
			return nil, fmt.Errorf("Rust client is not published for windows/%s", goarch)
		}
		return []string{fmt.Sprintf("rdev-client-rs-windows-%s.zip", goarch)}, nil
	default:
		return nil, fmt.Errorf("Rust client is not supported on %s/%s", goos, goarch)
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

var preflightCandidate = defaultPreflightCandidate

func defaultPreflightCandidate(ctx context.Context, binPath string) error {
	pctx, cancel := context.WithTimeout(ctx, 10*time.Second)
	defer cancel()
	cmd := exec.CommandContext(pctx, binPath, "--version")
	cmd.Dir = filepath.Dir(binPath)
	out, err := cmd.CombinedOutput()
	if err == nil {
		return nil
	}
	msg := strings.TrimSpace(string(out))
	if msg != "" {
		if len(msg) > 280 {
			msg = msg[:280] + "..."
		}
		return fmt.Errorf("pre-flight check failed (%v): %s", err, msg)
	}
	return fmt.Errorf("pre-flight check failed: %w", err)
}

func installBinaryFile(binBytes []byte, targetExe string) error {
	destDir := filepath.Dir(targetExe)
	if err := os.MkdirAll(destDir, 0o755); err != nil {
		return fmt.Errorf("create target dir: %w", err)
	}
	if _, err := os.Stat(targetExe); err == nil {
		if err := selfupdate.Apply(bytes.NewReader(binBytes), selfupdate.Options{TargetPath: targetExe}); err != nil {
			if rollbackErr := selfupdate.RollbackError(err); rollbackErr != nil {
				return fmt.Errorf("apply update failed: %w; rollback failed: %v", err, rollbackErr)
			}
			return err
		}
		return nil
	}
	// Target does not exist yet (relocated or deleted-binary recovery): write atomically.
	tmpFile, err := os.CreateTemp(destDir, ".rdev-install-*")
	if err != nil {
		return err
	}
	tmpPath := tmpFile.Name()
	if _, err := tmpFile.Write(binBytes); err != nil {
		_ = tmpFile.Close()
		_ = os.Remove(tmpPath)
		return err
	}
	if err := tmpFile.Sync(); err != nil {
		_ = tmpFile.Close()
		_ = os.Remove(tmpPath)
		return err
	}
	if err := tmpFile.Close(); err != nil {
		_ = os.Remove(tmpPath)
		return err
	}
	if err := os.Chmod(tmpPath, 0o755); err != nil {
		_ = os.Remove(tmpPath)
		return err
	}
	if err := os.Rename(tmpPath, targetExe); err != nil {
		_ = os.Remove(tmpPath)
		return err
	}
	return nil
}

func stageAndPreflightBinary(ctx context.Context, assetName string, data []byte) error {
	stageDir, err := os.MkdirTemp("", "rdev-preflight-*")
	if err != nil {
		return fmt.Errorf("create preflight dir: %w", err)
	}
	defer os.RemoveAll(stageDir)
	binName := "rdev-candidate"
	if runtime.GOOS == "windows" || strings.HasSuffix(strings.ToLower(assetName), ".exe") {
		binName += ".exe"
	}
	binPath := filepath.Join(stageDir, binName)
	if err := os.WriteFile(binPath, data, 0o755); err != nil {
		return fmt.Errorf("stage candidate binary: %w", err)
	}
	return preflightCandidate(ctx, binPath)
}

type stagedRustArchive struct {
	stageDir string
	binPath  string
	siblings []stagedSiblingFile
}

type stagedSiblingFile struct {
	rel  string
	path string
	mode os.FileMode
}

func (s *stagedRustArchive) cleanup() {
	if s != nil && s.stageDir != "" {
		_ = os.RemoveAll(s.stageDir)
	}
}

func stageAndPreflightRustArchive(ctx context.Context, assetName string, archiveBytes []byte) (*stagedRustArchive, error) {
	pkgDir := packageDirName(assetName)
	binName := rustBinaryName(runtime.GOOS)
	stageDir, err := os.MkdirTemp("", "rdev-preflight-*")
	if err != nil {
		return nil, fmt.Errorf("create preflight dir: %w", err)
	}
	staged := &stagedRustArchive{stageDir: stageDir}
	ok := false
	defer func() {
		if !ok {
			staged.cleanup()
		}
	}()

	extractEntry := func(rel string, r io.Reader, mode os.FileMode) error {
		clean := path.Clean(strings.TrimPrefix(strings.ReplaceAll(rel, "\\", "/"), "./"))
		if clean == "." || clean == "" || strings.HasPrefix(clean, "/") || strings.HasPrefix(clean, "../") || strings.Contains(clean, "/../") {
			return fmt.Errorf("unsafe archive entry path %q", rel)
		}
		sub := strings.TrimPrefix(clean, pkgDir+"/")
		if sub == clean || sub == "" {
			return nil
		}
		if sub == "VERSION.txt" || sub == "BUILD_INFO.txt" {
			return nil
		}
		dst := filepath.Join(stageDir, filepath.FromSlash(sub))
		relCheck, err := filepath.Rel(stageDir, dst)
		if err != nil || strings.HasPrefix(relCheck, "..") || filepath.IsAbs(relCheck) {
			return fmt.Errorf("unsafe sibling path %q", sub)
		}
		if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
			return err
		}
		writeMode := mode
		if sub == binName {
			writeMode = 0o755
		}
		f, err := os.OpenFile(dst, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, writeMode)
		if err != nil {
			return err
		}
		_, copyErr := io.Copy(f, r)
		closeErr := f.Close()
		if copyErr != nil {
			return copyErr
		}
		if closeErr != nil {
			return closeErr
		}
		if sub == binName {
			staged.binPath = dst
		} else {
			staged.siblings = append(staged.siblings, stagedSiblingFile{rel: sub, path: dst, mode: mode})
		}
		return nil
	}

	if strings.HasSuffix(assetName, ".tar.gz") {
		gz, err := gzip.NewReader(bytes.NewReader(archiveBytes))
		if err != nil {
			return nil, fmt.Errorf("open gzip archive: %w", err)
		}
		defer gz.Close()
		tr := tar.NewReader(gz)
		for {
			hdr, err := tr.Next()
			if errors.Is(err, io.EOF) {
				break
			}
			if err != nil {
				return nil, fmt.Errorf("read tar archive: %w", err)
			}
			if hdr.Typeflag != tar.TypeReg {
				continue
			}
			mode := os.FileMode(hdr.Mode) & 0o777
			if mode == 0 {
				mode = 0o644
			}
			if err := extractEntry(hdr.Name, tr, mode); err != nil {
				return nil, err
			}
		}
	} else if strings.HasSuffix(assetName, ".zip") {
		zr, err := zip.NewReader(bytes.NewReader(archiveBytes), int64(len(archiveBytes)))
		if err != nil {
			return nil, fmt.Errorf("open zip archive: %w", err)
		}
		for _, f := range zr.File {
			if f.FileInfo().IsDir() {
				continue
			}
			rc, err := f.Open()
			if err != nil {
				return nil, fmt.Errorf("open zip entry %s: %w", f.Name, err)
			}
			mode := f.Mode() & 0o777
			if mode == 0 {
				mode = 0o644
			}
			err = extractEntry(f.Name, rc, mode)
			_ = rc.Close()
			if err != nil {
				return nil, err
			}
		}
	} else {
		return nil, fmt.Errorf("unsupported archive format for %s", assetName)
	}

	if staged.binPath == "" {
		return nil, fmt.Errorf("binary %s/%s not found in %s", pkgDir, binName, assetName)
	}
	if err := preflightCandidate(ctx, staged.binPath); err != nil {
		return nil, err
	}
	ok = true
	return staged, nil
}

func installStagedRustArchive(staged *stagedRustArchive, targetExe string) error {
	destDir := filepath.Dir(targetExe)
	if err := os.MkdirAll(destDir, 0o755); err != nil {
		return fmt.Errorf("create target dir: %w", err)
	}
	for _, sib := range staged.siblings {
		targetPath := filepath.Join(destDir, filepath.FromSlash(sib.rel))
		relCheck, err := filepath.Rel(destDir, targetPath)
		if err != nil || strings.HasPrefix(relCheck, "..") || filepath.IsAbs(relCheck) {
			return fmt.Errorf("unsafe sibling path %q", sib.rel)
		}
		if err := os.MkdirAll(filepath.Dir(targetPath), 0o755); err != nil {
			return err
		}
		srcBytes, err := os.ReadFile(sib.path)
		if err != nil {
			return err
		}
		tmpPath := targetPath + ".rdev-tmp"
		if err := os.WriteFile(tmpPath, srcBytes, sib.mode); err != nil {
			return err
		}
		if err := os.Rename(tmpPath, targetPath); err != nil {
			_ = os.Remove(tmpPath)
			return err
		}
	}
	binBytes, err := os.ReadFile(staged.binPath)
	if err != nil {
		return err
	}
	return installBinaryFile(binBytes, targetExe)
}

// applyExtractedRustArchive extracts the signed Rust client archive (.tar.gz or
// .zip), installs sibling runtime files (e.g. Windows DLLs or macOS Frameworks)
// into filepath.Dir(targetExe), and atomically replaces targetExe with the
// extracted rdev-client-rs binary.
func applyExtractedRustArchive(assetName string, archiveBytes []byte, targetExe string) error {
	origPreflight := preflightCandidate
	preflightCandidate = func(context.Context, string) error { return nil }
	staged, err := stageAndPreflightRustArchive(context.Background(), assetName, archiveBytes)
	preflightCandidate = origPreflight
	if err != nil {
		return err
	}
	defer staged.cleanup()
	return installStagedRustArchive(staged, targetExe)
}
