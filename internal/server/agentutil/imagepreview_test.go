package agentutil

import (
	"bytes"
	"encoding/base64"
	"image"
	"image/color"
	"image/png"
	"strings"
	"testing"

	"golang.org/x/image/bmp"
)

func TestImagePreviewIsBoundedAndRejectsInvalid(t *testing.T) {
	var buf bytes.Buffer
	if err := png.Encode(&buf, image.NewRGBA(image.Rect(0, 0, 1200, 800))); err != nil {
		t.Fatal(err)
	}
	preview := ImagePreview(buf.Bytes())
	if !strings.HasPrefix(preview, "data:image/png;base64,") {
		t.Fatal("missing preview")
	}
	data, err := base64.StdEncoding.DecodeString(strings.SplitN(preview, ",", 2)[1])
	if err != nil {
		t.Fatal(err)
	}
	cfg, _, err := image.DecodeConfig(bytes.NewReader(data))
	if err != nil || cfg.Width != 640 || cfg.Height > 640 {
		t.Fatalf("bad preview: %+v %v", cfg, err)
	}
	if ImagePreview([]byte("invalid image")) != "" {
		t.Fatal("invalid image accepted")
	}
}

func TestAttachmentPreviewPreservesAlphaButToolPreviewRemainsJPEG(t *testing.T) {
	source := image.NewNRGBA(image.Rect(0, 0, 20, 20))
	source.SetNRGBA(10, 10, color.NRGBA{R: 255, A: 128})
	var encoded bytes.Buffer
	if err := png.Encode(&encoded, source); err != nil {
		t.Fatal(err)
	}
	for _, tc := range []struct {
		name, preview, mime string
		alpha               bool
	}{
		{"attachment", ImagePreview(encoded.Bytes()), "png", true},
		{"tool", BoundedImagePreview(encoded.Bytes(), 8192), "jpeg", false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if !strings.HasPrefix(tc.preview, "data:image/"+tc.mime+";base64,") {
				t.Fatalf("wrong preview MIME: %.30s", tc.preview)
			}
			raw, err := base64.StdEncoding.DecodeString(strings.SplitN(tc.preview, ",", 2)[1])
			if err != nil {
				t.Fatal(err)
			}
			decoded, _, err := image.Decode(bytes.NewReader(raw))
			if err != nil {
				t.Fatal(err)
			}
			_, _, _, corner := decoded.At(0, 0).RGBA()
			_, _, _, middle := decoded.At(10, 10).RGBA()
			if tc.alpha && (corner != 0 || middle != 128*257) {
				t.Fatalf("alpha lost: corner=%d middle=%d", corner, middle)
			}
			if !tc.alpha && corner != 65535 {
				t.Fatalf("tool JPEG not opaque: %d", corner)
			}
		})
	}
}

func TestBMPAttachmentPreviewAndEncodedSizeBound(t *testing.T) {
	source := image.NewRGBA(image.Rect(0, 0, 80, 80))
	for y := 0; y < 80; y++ {
		for x := 0; x < 80; x++ {
			source.Set(x, y, color.RGBA{R: uint8(x * 3), G: uint8(y * 3), A: 255})
		}
	}
	var encoded bytes.Buffer
	if err := bmp.Encode(&encoded, source); err != nil {
		t.Fatal(err)
	}
	preview := ImagePreview(encoded.Bytes())
	if !strings.HasPrefix(preview, "data:image/jpeg;base64,") {
		t.Fatal("BMP preview missing")
	}
	encoded.Reset()
	source.Set(0, 0, color.Transparent)
	if err := png.Encode(&encoded, source); err != nil {
		t.Fatal(err)
	}
	preview = EncodeImagePreview(encoded.Bytes(), 200, true)
	if !strings.HasPrefix(preview, "data:image/png;base64,") {
		t.Fatal("bounded transparent preview missing")
	}
	raw, err := base64.StdEncoding.DecodeString(strings.SplitN(preview, ",", 2)[1])
	if err != nil {
		t.Fatal(err)
	}
	if len(raw) > 200 {
		t.Fatalf("size limit exceeded: %d", len(raw))
	}
	if EncodeImagePreview(encoded.Bytes(), 1, true) != "" {
		t.Fatal("impossible size limit accepted")
	}
}
