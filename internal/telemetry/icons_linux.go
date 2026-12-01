//go:build linux

package telemetry

import (
	"bufio"
	"os"
	"path/filepath"
	"strings"
	"sync"
)

type linuxDesktopIndex struct {
	once    sync.Once
	byExec  map[string]string // lower exe basename -> Icon value
	byName  map[string]string // lower desktop Name/WMClass -> Icon value
	iconDir []string
}

var linuxIcons linuxDesktopIndex

func (idx *linuxDesktopIndex) init() {
	idx.once.Do(func() {
		idx.byExec = make(map[string]string, 256)
		idx.byName = make(map[string]string, 256)

		dataDirs := linuxXDGDataDirs()
		appDirs := make([]string, 0, len(dataDirs)+2)
		for _, d := range dataDirs {
			appDirs = append(appDirs, filepath.Join(d, "applications"))
			idx.iconDir = append(idx.iconDir, filepath.Join(d, "icons"))
		}
		idx.iconDir = append(idx.iconDir, "/usr/share/pixmaps")

		for _, dir := range appDirs {
			entries, err := os.ReadDir(dir)
			if err != nil {
				continue
			}
			for _, e := range entries {
				if e.IsDir() || !strings.HasSuffix(e.Name(), ".desktop") {
					continue
				}
				idx.parseDesktopFile(filepath.Join(dir, e.Name()))
			}
		}
	})
}

func linuxXDGDataDirs() []string {
	var dirs []string
	seen := make(map[string]bool)
	add := func(d string) {
		d = strings.TrimSpace(d)
		if d == "" || seen[d] {
			return
		}
		seen[d] = true
		dirs = append(dirs, d)
	}
	if home, err := os.UserHomeDir(); err == nil && home != "" {
		if xdgHome := os.Getenv("XDG_DATA_HOME"); xdgHome != "" {
			add(xdgHome)
		} else {
			add(filepath.Join(home, ".local", "share"))
		}
		add(filepath.Join(home, ".local", "share", "flatpak", "exports", "share"))
	}
	if xdgDirs := os.Getenv("XDG_DATA_DIRS"); xdgDirs != "" {
		for _, d := range strings.Split(xdgDirs, ":") {
			add(d)
		}
	}
	add("/usr/local/share")
	add("/usr/share")
	add("/var/lib/flatpak/exports/share")
	add("/var/lib/snapd/desktop")
	return dirs
}

func (idx *linuxDesktopIndex) parseDesktopFile(path string) {
	f, err := os.Open(path)
	if err != nil {
		return
	}
	defer f.Close()

	inMain := false
	var execVal, iconVal, nameVal, wmClass string
	scanner := bufio.NewScanner(f)
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if line == "" || line[0] == '#' {
			continue
		}
		if line[0] == '[' {
			inMain = line == "[Desktop Entry]"
			continue
		}
		if !inMain {
			continue
		}
		k, v, ok := strings.Cut(line, "=")
		if !ok {
			continue
		}
		k = strings.TrimSpace(k)
		v = strings.TrimSpace(v)
		switch k {
		case "Exec":
			if execVal == "" {
				execVal = v
			}
		case "Icon":
			if iconVal == "" {
				iconVal = v
			}
		case "Name":
			if nameVal == "" {
				nameVal = v
			}
		case "StartupWMClass":
			if wmClass == "" {
				wmClass = v
			}
		}
	}
	if iconVal == "" {
		return
	}
	if bin := extractDesktopExecBase(execVal); bin != "" {
		key := strings.ToLower(bin)
		if _, exists := idx.byExec[key]; !exists {
			idx.byExec[key] = iconVal
		}
	}
	for _, alias := range []string{wmClass, nameVal, strings.TrimSuffix(filepath.Base(path), ".desktop")} {
		if a := strings.ToLower(strings.TrimSpace(alias)); a != "" {
			if _, exists := idx.byName[a]; !exists {
				idx.byName[a] = iconVal
			}
		}
	}
}

func extractDesktopExecBase(execLine string) string {
	fields := strings.Fields(execLine)
	for _, f := range fields {
		f = strings.Trim(f, `"'`)
		if f == "" || f == "env" || strings.Contains(f, "=") || strings.HasPrefix(f, "%") || strings.HasPrefix(f, "-") {
			continue
		}
		return filepath.Base(f)
	}
	return ""
}

func (idx *linuxDesktopIndex) resolveIconPath(iconName string) string {
	if iconName == "" {
		return ""
	}
	if filepath.IsAbs(iconName) {
		if fileExists(iconName) {
			return iconName
		}
		return ""
	}
	themes := []string{"hicolor", "Adwaita", "Papirus", "breeze", "Yaru", "elementary"}
	sizes := []string{"32x32", "48x48", "64x64", "scalable", "128x128", "24x24", "256x256"}
	exts := []string{".png", ".svg"}

	// Try direct pixmaps / icons match first if iconName already has an extension.
	hasExt := strings.HasSuffix(strings.ToLower(iconName), ".png") || strings.HasSuffix(strings.ToLower(iconName), ".svg")
	for _, root := range idx.iconDir {
		if filepath.Base(root) == "pixmaps" {
			if hasExt {
				p := filepath.Join(root, iconName)
				if fileExists(p) {
					return p
				}
			} else {
				for _, ext := range exts {
					p := filepath.Join(root, iconName+ext)
					if fileExists(p) {
						return p
					}
				}
			}
			continue
		}
		for _, theme := range themes {
			for _, sz := range sizes {
				dir := filepath.Join(root, theme, sz, "apps")
				if hasExt {
					p := filepath.Join(dir, iconName)
					if fileExists(p) {
						return p
					}
				} else {
					for _, ext := range exts {
						p := filepath.Join(dir, iconName+ext)
						if fileExists(p) {
							return p
						}
					}
				}
			}
		}
	}
	return ""
}

func resolveProcessIcon(name, exePath string) string {
	bin := strings.ToLower(strings.TrimSpace(filepath.Base(exePath)))
	procName := strings.ToLower(strings.TrimSpace(name))
	cacheKey := bin
	if cacheKey == "" || cacheKey == "." || cacheKey == "/" {
		cacheKey = procName
	}
	return cachedProcessIcon(cacheKey, func() string {
		linuxIcons.init()
		var iconName string
		if bin != "" && bin != "." && bin != "/" {
			iconName = linuxIcons.byExec[bin]
		}
		if iconName == "" && procName != "" {
			iconName = linuxIcons.byExec[procName]
		}
		if iconName == "" && procName != "" {
			iconName = linuxIcons.byName[procName]
		}
		if iconName == "" && bin != "" {
			iconName = linuxIcons.byName[bin]
		}
		if iconName == "" {
			return ""
		}
		path := linuxIcons.resolveIconPath(iconName)
		if path == "" {
			return ""
		}
		return encodeIconFileToDataURI(path)
	})
}

func recordProcessMemoryHint(_ string, _ uint64) {}
