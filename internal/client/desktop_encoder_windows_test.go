//go:build windows

package client

import (
	"bytes"
	"fmt"
	"image"
	"os"
	"testing"

	h264 "github.com/oops1/go.264"
)

// TestWindowsHardwareH264 is an opt-in real-GPU test. Capability registration
// alone is not proof: require hardware output and decode it using the CPU.
// RDEV_TEST_HARDWARE_H264=1 go test ./internal/client -run TestWindowsHardwareH264 -v
func TestWindowsHardwareH264(t *testing.T) {
	if os.Getenv("RDEV_TEST_HARDWARE_H264") != "1" {
		t.Skip("set RDEV_TEST_HARDWARE_H264=1 to require a real hardware encoder")
	}
	for _, size := range []image.Point{{640, 480}, {1280, 720}, {1920, 1080}} {
		t.Run(fmt.Sprintf("%dx%d", size.X, size.Y), func(t *testing.T) {
			enc, err := newGo264DesktopEncoder(size.X, size.Y, 75, 30)
			if err != nil {
				t.Fatal(err)
			}
			defer enc.Close()
			t.Logf("backend=%s fallback=%s", enc.Backend(), enc.FallbackReason())
			if desktopEncoderAcceleration(enc.Backend()) != "hardware" {
				t.Fatalf("hardware encoder unavailable: %s", enc.FallbackReason())
			}
			dec := h264.NewDecoderWithConfig(h264.DecoderConfig{ForceSoftware: true})
			defer dec.Close()
			frame := image.NewRGBA(image.Rect(0, 0, size.X, size.Y))
			var out bytes.Buffer
			emitted, decoded := 0, 0
			const frames = 24
			for n := 0; n < frames; n++ {
				for y := 0; y < size.Y; y++ {
					for x := 0; x < size.X; x++ {
						i := frame.PixOffset(x, y)
						frame.Pix[i], frame.Pix[i+1], frame.Pix[i+2], frame.Pix[i+3] = byte(x+n*7), byte(y+n*3), byte(x+y+n), 255
					}
				}
				out.Reset()
				if err := enc.Encode(frame, &out); err != nil {
					t.Fatalf("frame %d: %v", n, err)
				}
				if out.Len() == 0 {
					continue
				}
				if enc.CodecInfo().Codec == "" {
					t.Fatal("hardware output has no codec headers")
				}
				annexB, types, err := testAVCCToAnnexB(out.Bytes()[1:])
				if err != nil {
					t.Fatal(err)
				}
				if emitted == 0 {
					for _, typ := range []byte{7, 8, 5} {
						if !bytes.Contains(types, []byte{typ}) {
							t.Fatalf("first output NAL types %v missing %d", types, typ)
						}
					}
				}
				emitted++
				pics, err := dec.Decode(annexB)
				if err != nil {
					t.Fatalf("decode frame %d: %v", n, err)
				}
				for _, pic := range pics {
					if pic.Width != size.X || pic.Height != size.Y {
						t.Fatalf("decoded %dx%d, want %s", pic.Width, pic.Height, size)
					}
					decoded++
				}
			}
			pics, err := dec.Flush()
			if err != nil {
				t.Fatal(err)
			}
			for _, pic := range pics {
				if pic.Width != size.X || pic.Height != size.Y {
					t.Fatalf("decoded %dx%d, want %s", pic.Width, pic.Height, size)
				}
				decoded++
			}
			if emitted == 0 || decoded != emitted {
				t.Fatalf("submitted=%d emitted=%d decoded=%d", frames, emitted, decoded)
			}
			t.Logf("codec=%s submitted=%d emitted=%d decoded=%d", enc.CodecInfo().Codec, frames, emitted, decoded)
		})
	}
}
