package server

import (
	"testing"

	"rdev/internal/protocol"
)

func TestNormalizeDesktopRequestRelaxedBounds(t *testing.T) {
	def := normalizeDesktopRequest(protocol.Message{})
	if def.FPS != 60 || def.Quality != 85 || def.Width != 0 || def.Height != 0 {
		t.Fatalf("defaults = %+v, want FPS=60 Quality=85 Width=0 Height=0", def)
	}

	high := normalizeDesktopRequest(protocol.Message{
		FPS:     144,
		Quality: 100,
		Width:   5120,
		Height:  2880,
	})
	if high.FPS != 144 || high.Quality != 100 || high.Width != 5120 || high.Height != 2880 {
		t.Fatalf("high-res/fps request clamped unexpectedly: %+v", high)
	}

	clamped := normalizeDesktopRequest(protocol.Message{
		FPS:     999,
		Quality: 150,
		Width:   99999,
		Height:  99999,
	})
	if clamped.FPS != 240 || clamped.Quality != 100 || clamped.Width != 15360 || clamped.Height != 8640 {
		t.Fatalf("ceiling clamp unexpected: %+v", clamped)
	}
}
