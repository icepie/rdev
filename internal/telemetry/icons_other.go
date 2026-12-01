//go:build !linux && !darwin && !windows

package telemetry

func resolveProcessIcon(_, _ string) string {
	return ""
}

func recordProcessMemoryHint(_ string, _ uint64) {}
