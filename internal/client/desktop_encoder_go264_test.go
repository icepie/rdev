package client

import (
	"bytes"
	"encoding/binary"
	"errors"
	"image"
	"image/color"
	"os/exec"
	"strings"
	"testing"
	"time"

	h264 "github.com/oops1/go.264"
)

func TestGo264DesktopEncoderProducesDecodableAVCCKeyframe(t *testing.T) {
	encoder, err := newSoftwareGo264DesktopEncoder(64, 48, 60, 8)
	if err != nil {
		t.Fatal(err)
	}
	defer encoder.Close()

	codecInfo := encoder.CodecInfo()
	if !strings.HasPrefix(codecInfo.Codec, "avc1.") || len(codecInfo.Description) < 11 || codecInfo.Description[0] != 1 {
		t.Fatalf("codec info = %#v, want AVCDecoderConfigurationRecord", codecInfo)
	}

	frame := image.NewRGBA(image.Rect(0, 0, 64, 48))
	for y := range 48 {
		for x := range 64 {
			frame.SetRGBA(x, y, color.RGBA{R: uint8(x * 4), G: uint8(y * 5), B: uint8((x + y) * 2), A: 255})
		}
	}
	var payload bytes.Buffer
	if err := encoder.Encode(frame, &payload); err != nil {
		t.Fatal(err)
	}
	if payload.Len() < 6 || payload.Bytes()[0] != 1 {
		t.Fatalf("payload starts % x, want keyframe flag and AVCC data", payload.Bytes())
	}

	annexB, types, err := testAVCCToAnnexB(payload.Bytes()[1:])
	if err != nil {
		t.Fatal(err)
	}
	for _, required := range []byte{7, 8, 5} {
		if !bytes.Contains(types, []byte{required}) {
			t.Fatalf("NAL types = %v, want type %d", types, required)
		}
	}

	decoder := h264.NewDecoderWithConfig(h264.DecoderConfig{ForceSoftware: true})
	defer decoder.Close()
	frames, err := decoder.Decode(annexB)
	if err != nil {
		t.Fatal(err)
	}
	if len(frames) == 0 {
		frames, err = decoder.Flush()
		if err != nil {
			t.Fatal(err)
		}
	}
	if len(frames) != 1 || frames[0].Width != 64 || frames[0].Height != 48 {
		t.Fatalf("decoded frames = %#v, want one 64x48 frame", frames)
	}
}

func TestGo264DesktopStreamDecodesWithFFmpeg(t *testing.T) {
	ffmpeg, err := exec.LookPath("ffmpeg")
	if err != nil {
		t.Skip("ffmpeg is not installed")
	}
	const width, height, frameCount = 64, 48, 16
	encoder, err := newSoftwareGo264DesktopEncoder(width, height, 60, 8)
	if err != nil {
		t.Fatal(err)
	}
	defer encoder.Close()

	frame := image.NewRGBA(image.Rect(0, 0, width, height))
	var stream bytes.Buffer
	for n := range frameCount {
		for y := range height {
			for x := range width {
				frame.SetRGBA(x, y, color.RGBA{
					R: uint8(x*4 + n*7),
					G: uint8(y*5 + n*3),
					B: uint8((x+y)*2 + n*11),
					A: 255,
				})
			}
		}
		var payload bytes.Buffer
		if err := encoder.Encode(frame, &payload); err != nil {
			t.Fatalf("encode frame %d: %v", n, err)
		}
		annexB, _, err := testAVCCToAnnexB(payload.Bytes()[1:])
		if err != nil {
			t.Fatalf("convert frame %d: %v", n, err)
		}
		stream.Write(annexB)
	}

	// Count decoded pictures directly. Older FFmpeg defaults can drop frames
	// while synchronizing raw output to a guessed constant frame rate.
	var decoded, stderr bytes.Buffer
	decode := func(option, value string) error {
		decoded.Reset()
		stderr.Reset()
		cmd := exec.Command(ffmpeg, "-v", "error", "-f", "h264", "-i", "pipe:0",
			option, value, "-f", "rawvideo", "-pix_fmt", "yuv420p", "pipe:1")
		cmd.Stdin = bytes.NewReader(stream.Bytes())
		cmd.Stdout = &decoded
		cmd.Stderr = &stderr
		return cmd.Run()
	}
	err = decode("-fps_mode", "passthrough")
	if err != nil && strings.Contains(stderr.String(), "Unrecognized option 'fps_mode'") {
		err = decode("-vsync", "0")
	}
	if err != nil {
		t.Fatalf("ffmpeg decode: %v: %s", err, stderr.String())
	}
	if want := width * height * 3 / 2 * frameCount; decoded.Len() != want {
		t.Fatalf("ffmpeg decoded %d bytes, want %d complete I420 frames", decoded.Len(), want)
	}
}

func testAVCCToAnnexB(avcc []byte) ([]byte, []byte, error) {
	annexB := make([]byte, 0, len(avcc))
	var types []byte
	for len(avcc) > 0 {
		if len(avcc) < 4 {
			return nil, nil, errTestInvalidAVCC
		}
		length := int(binary.BigEndian.Uint32(avcc[:4]))
		avcc = avcc[4:]
		if length <= 0 || length > len(avcc) {
			return nil, nil, errTestInvalidAVCC
		}
		annexB = append(annexB, 0, 0, 0, 1)
		annexB = append(annexB, avcc[:length]...)
		types = append(types, avcc[0]&0x1f)
		avcc = avcc[length:]
	}
	return annexB, types, nil
}

var errTestInvalidAVCC = errors.New("invalid AVCC payload")

func TestRGBAToI420MatchesStdlibColorConversion(t *testing.T) {
	base := image.NewRGBA(image.Rect(0, 0, 12, 10))
	for y := 0; y < 10; y++ {
		for x := 0; x < 12; x++ {
			a := uint8(255)
			if (x+y)%5 == 0 {
				a = 128
			} else if (x+y)%7 == 0 {
				a = 0
			}
			r := uint8((x * 23) & 0xff)
			g := uint8((y * 29) & 0xff)
			b := uint8(((x + y) * 17) & 0xff)
			if a < 255 {
				r = uint8(uint16(r) * uint16(a) / 255)
				g = uint8(uint16(g) * uint16(a) / 255)
				b = uint8(uint16(b) * uint16(a) / 255)
			}
			base.SetRGBA(x, y, color.RGBA{R: r, G: g, B: b, A: a})
		}
	}
	sub := base.SubImage(image.Rect(2, 2, 10, 8)).(*image.RGBA)
	w, h := sub.Bounds().Dx(), sub.Bounds().Dy()
	got := make([]byte, w*h*3/2)
	rgbaToI420(got, sub)

	want := make([]byte, w*h*3/2)
	lumaSize := w * h
	cw := w / 2
	for cy := 0; cy < h/2; cy++ {
		for cx := 0; cx < cw; cx++ {
			var cbSum, crSum uint16
			for dy := 0; dy < 2; dy++ {
				for dx := 0; dx < 2; dx++ {
					x, y := cx*2+dx, cy*2+dy
					off := sub.PixOffset(sub.Bounds().Min.X+x, sub.Bounds().Min.Y+y)
					r, g, b := unpremultipliedRGBA(sub.Pix, off)
					yy, cb, cr := color.RGBToYCbCr(r, g, b)
					want[y*w+x] = yy
					cbSum += uint16(cb)
					crSum += uint16(cr)
				}
			}
			want[lumaSize+cy*cw+cx] = byte((cbSum + 2) / 4)
			want[lumaSize+lumaSize/4+cy*cw+cx] = byte((crSum + 2) / 4)
		}
	}
	if !bytes.Equal(got, want) {
		t.Fatalf("rgbaToI420 output differed from color.RGBToYCbCr reference")
	}
}

type bufferedH264TestEncoder struct {
	calls int
}

func (e *bufferedH264TestEncoder) Format() string  { return desktopFormatH264 }
func (e *bufferedH264TestEncoder) Backend() string { return "mediafoundation" }
func (e *bufferedH264TestEncoder) CodecInfo() desktopCodecInfo {
	return desktopCodecInfo{Codec: "avc1.4D001E"}
}
func (e *bufferedH264TestEncoder) Close() {}
func (e *bufferedH264TestEncoder) Encode(_ *image.RGBA, out *bytes.Buffer) error {
	e.calls++
	if e.calls == 1 {
		return nil // simulate async hardware MFT warmup buffering
	}
	out.Write([]byte{1, 0, 0, 0, 1, 0x65})
	return nil
}

func TestDesktopFrameSenderSkipsBufferedH264WarmupFrame(t *testing.T) {
	sender := newDesktopFrameSender(&bufferedH264TestEncoder{})
	frame := image.NewRGBA(image.Rect(0, 0, 4, 4))
	now := time.Unix(100, 0)

	payload, send, err := sender.tick(frame, now)
	if err != nil || send || len(payload) != 0 {
		t.Fatalf("warmup tick = (%v, %t, %v), want (nil, false, nil)", payload, send, err)
	}
	payload, send, err = sender.tick(frame, now.Add(33*time.Millisecond))
	if err != nil || !send || len(payload) == 0 {
		t.Fatalf("second tick = (%v, %t, %v), want emitted access unit", payload, send, err)
	}
}
