//go:build darwin

package telemetry

import (
	"os"
	"path/filepath"
	"strings"
	"unsafe"
)

// findDarwinAppBundle walks up from an executable path (e.g.
// "/Applications/Safari.app/Contents/MacOS/Safari") to return "/Applications/Safari.app".
func findDarwinAppBundle(exePath string) string {
	p := filepath.Clean(exePath)
	for {
		if strings.HasSuffix(strings.ToLower(p), ".app") {
			return p
		}
		parent := filepath.Dir(p)
		if parent == p || parent == "" || parent == "." {
			return ""
		}
		p = parent
	}
}

func readPlistIconName(plistBytes []byte) string {
	// Fast path: XML plist.
	if len(plistBytes) > 5 && string(plistBytes[:5]) == "<?xml" {
		txt := string(plistBytes)
		if v := parseXMLPlistStringValue(txt, "CFBundleIconFile"); v != "" {
			return v
		}
		if v := parseXMLPlistStringValue(txt, "CFBundleIconName"); v != "" {
			return v
		}
	}
	// Binary plist (bplist00) via native CoreFoundation CFPropertyListCreateWithData (0 subprocesses).
	api := initDarwinIOKit()
	if api == nil || api.cfDataCreate == nil || api.cfPlistCreateWithData == nil || len(plistBytes) == 0 {
		return ""
	}
	cfData := api.cfDataCreate(0, &plistBytes[0], len(plistBytes))
	if cfData == 0 {
		return ""
	}
	defer api.cfRelease(cfData)

	var format, errRef uintptr
	plist := api.cfPlistCreateWithData(0, cfData, 0, &format, &errRef)
	if errRef != 0 {
		api.cfRelease(errRef)
	}
	if plist == 0 {
		return ""
	}
	defer api.cfRelease(plist)

	if v, ok := api.dictString(plist, "CFBundleIconFile"); ok && v != "" {
		return v
	}
	if v, ok := api.dictString(plist, "CFBundleIconName"); ok && v != "" {
		return v
	}
	return ""
}

func resolveProcessIcon(_, exePath string) string {
	bundle := findDarwinAppBundle(exePath)
	if bundle == "" {
		return ""
	}
	return cachedProcessIcon(bundle, func() string {
		resDir := filepath.Join(bundle, "Contents", "Resources")
		var icnsCandidates []string

		if plistRaw, err := os.ReadFile(filepath.Join(bundle, "Contents", "Info.plist")); err == nil && len(plistRaw) > 0 {
			if iconName := strings.TrimSpace(readPlistIconName(plistRaw)); iconName != "" {
				if strings.HasSuffix(strings.ToLower(iconName), ".icns") {
					icnsCandidates = append(icnsCandidates, filepath.Join(resDir, iconName))
				} else {
					icnsCandidates = append(icnsCandidates, filepath.Join(resDir, iconName+".icns"))
				}
			}
		}
		icnsCandidates = append(icnsCandidates, filepath.Join(resDir, "AppIcon.icns"))
		if entries, err := os.ReadDir(resDir); err == nil {
			for _, e := range entries {
				if !e.IsDir() && strings.HasSuffix(strings.ToLower(e.Name()), ".icns") {
					icnsCandidates = append(icnsCandidates, filepath.Join(resDir, e.Name()))
					break
				}
			}
		}

		for _, path := range icnsCandidates {
			raw, err := os.ReadFile(path)
			if err != nil || len(raw) < 16 {
				continue
			}
			if pngChunk := extractICNSPNG(raw); len(pngChunk) > 0 {
				if uri := encodePNGIconBytes(pngChunk); uri != "" {
					return uri
				}
			}
		}
		return ""
	})
}

func recordProcessMemoryHint(_ string, _ uint64) {}

var _ = unsafe.Pointer(nil)
