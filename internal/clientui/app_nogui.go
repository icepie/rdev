//go:build nogui || android || !((linux && (amd64 || arm64)) || (darwin && (amd64 || arm64)) || (windows && (amd64 || arm64)))

package clientui

// Supported reports whether this binary was built with native GUI support.
func Supported() bool { return false }

// Run returns ErrGUINotBuilt on headless-only builds.
func Run(LaunchOptions) error { return ErrGUINotBuilt }
