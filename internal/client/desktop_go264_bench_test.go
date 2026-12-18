package client

import (
	"bytes"
	"image"
	"image/color"
	"testing"
)

// Include RGBA conversion and AVCC framing, but exclude capture and transport.
// The center 640x360 region scrolls over a static 1080p background.
func BenchmarkGo264DesktopRGBA(b *testing.B) {
	const w, h = 1920, 1080
	var frames [12]*image.RGBA
	for i := range frames {
		img := image.NewRGBA(image.Rect(0, 0, w, h))
		for y := range h {
			for x := range w {
				sx := x
				if x >= 640 && x < 1280 && y >= 360 && y < 720 {
					sx += i * 5
				}
				img.SetRGBA(x, y, color.RGBA{R: byte(sx / 32 * 17), G: byte(y / 24 * 13), B: byte((sx ^ y) / 8), A: 255})
			}
		}
		frames[i] = img
	}
	enc, err := newSoftwareGo264DesktopEncoder(w, h, 60, 30)
	if err != nil {
		b.Fatal(err)
	}
	defer enc.Close()
	var out bytes.Buffer
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		out.Reset()
		if err := enc.Encode(frames[i%len(frames)], &out); err != nil {
			b.Fatal(err)
		}
		if out.Len() == 0 {
			b.Fatal("missing encoded frame")
		}
	}
	b.StopTimer()
	b.ReportMetric(float64(b.N)/b.Elapsed().Seconds(), "frames/s")
}
