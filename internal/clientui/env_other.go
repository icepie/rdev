//go:build (!linux && !darwin && !windows) || android

package clientui

// HasGUIEnvironment returns false on platforms without desktop GUI support.
func HasGUIEnvironment() (bool, string) {
	return false, "platform does not provide a desktop GUI environment"
}
