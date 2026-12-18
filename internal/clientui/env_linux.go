//go:build linux && !android

package clientui

import (
	"os"
	"strings"
)

// HasGUIEnvironment checks whether an X11 or Wayland display session is present.
func HasGUIEnvironment() (bool, string) {
	if strings.TrimSpace(os.Getenv("WAYLAND_DISPLAY")) != "" {
		return true, ""
	}
	if strings.TrimSpace(os.Getenv("DISPLAY")) != "" {
		return true, ""
	}
	return false, "no DISPLAY or WAYLAND_DISPLAY environment variable"
}
