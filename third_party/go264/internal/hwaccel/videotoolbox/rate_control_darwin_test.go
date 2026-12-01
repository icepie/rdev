//go:build darwin && (amd64 || arm64)

package videotoolbox

import "testing"

func TestFallbackBitrateTracksRequestedQP(t *testing.T) {
	cfg := Config{Width: 1280, Height: 720, FPSNum: 30, FPSDen: 1, QP: 26}
	baseline := fallbackBitrate(cfg)
	cfg.QP = 18
	higherQuality := fallbackBitrate(cfg)
	cfg.QP = 40
	lowerQuality := fallbackBitrate(cfg)
	if higherQuality <= baseline || baseline <= lowerQuality {
		t.Fatalf("fallback bitrates do not follow QP: QP18=%d QP26=%d QP40=%d", higherQuality, baseline, lowerQuality)
	}
}

func TestFallbackBitrateHasAFloor(t *testing.T) {
	cfg := Config{Width: 128, Height: 96, FPSNum: 1, FPSDen: 1, QP: 51}
	if got := fallbackBitrate(cfg); got != 100000 {
		t.Fatalf("fallback bitrate = %d, want 100000", got)
	}
}
