//go:build darwin

package clientui

import (
	"os"
	"strings"
)

// HasGUIEnvironment reports whether the process appears to run in a macOS Aqua
// desktop session rather than a headless SSH/CI shell.
func HasGUIEnvironment() (bool, string) {
	if strings.TrimSpace(os.Getenv("SSH_CONNECTION")) != "" || strings.TrimSpace(os.Getenv("SSH_TTY")) != "" {
		if strings.TrimSpace(os.Getenv("TERM_PROGRAM")) == "" && strings.TrimSpace(os.Getenv("Apple_PubSub_Socket_Render")) == "" {
			return false, "headless SSH session on macOS"
		}
	}
	if strings.EqualFold(strings.TrimSpace(os.Getenv("CI")), "true") {
		return false, "CI environment"
	}
	return true, ""
}
