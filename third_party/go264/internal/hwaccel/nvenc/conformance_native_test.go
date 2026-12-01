//go:build (linux && (amd64 || arm64)) || (windows && amd64)

package nvenc

import (
	"testing"

	"github.com/oops1/go.264/internal/decoder"
)

func TestOurDecoderReadsWhatTheAdapterWrote(t *testing.T) {
	requireAdapter(t)
	stream, name := encodeProbeStream(t)

	d := decoder.New()
	pics, err := d.Decode(stream)
	if err != nil {
		t.Fatalf("our decoder refused the stream from %s: %v", name, err)
	}
	rest, err := d.Flush()
	if err != nil {
		t.Fatalf("our decoder refused to flush the stream from %s: %v", name, err)
	}
	pics = append(pics, rest...)
	if len(pics) == 0 {
		t.Fatalf("%s produced a stream our decoder read as no pictures", name)
	}
	if len(pics) > probeFrames {
		t.Fatalf("%s produced %d pictures from %d frames", name, len(pics), probeFrames)
	}
	for i, p := range pics {
		if p.CropWidth != probeWidth || p.CropHeight != probeHeight {
			t.Fatalf("%s picture %d is %dx%d, want %dx%d",
				name, i, p.CropWidth, p.CropHeight, probeWidth, probeHeight)
		}
	}
	t.Logf("%s: our decoder read %d pictures from %d bytes", name, len(pics), len(stream))
}

func TestOurDecoderAgreesWithFFmpegOnAnAdapterStream(t *testing.T) {
	requireAdapter(t)
	stream, name := encodeProbeStream(t)
	ref := decodeWithFFmpeg(t, stream)

	d := decoder.New()
	pics, err := d.Decode(stream)
	if err != nil {
		t.Fatalf("our decoder refused the stream from %s: %v", name, err)
	}
	rest, err := d.Flush()
	if err != nil {
		t.Fatalf("flush: %v", err)
	}
	pics = append(pics, rest...)

	size := I420Size(probeWidth, probeHeight)
	if len(ref) != size*len(pics) {
		t.Fatalf("ffmpeg produced %d bytes for %d pictures, want %d", len(ref), len(pics), size*len(pics))
	}
	got := make([]byte, size)
	for i, p := range pics {
		p.CopyOut(got)
		want := ref[i*size : (i+1)*size]
		for j := range got {
			if got[j] != want[j] {
				t.Fatalf("%s picture %d: ffmpeg says %d at sample %d, ours says %d",
					name, i, want[j], j, got[j])
			}
		}
	}
	t.Logf("%s: %d pictures decode identically in ffmpeg and in our decoder", name, len(pics))
}

func TestTheBackendOffersEncodingUnderItsName(t *testing.T) {
	b := Backend()
	if b.Name != backendName || b.ProbeEncode == nil || b.ProbeDecode != nil {
		t.Fatalf("Backend() = %q with encode probe %v and decode probe %v, want %q encoding only",
			b.Name, b.ProbeEncode != nil, b.ProbeDecode != nil, backendName)
	}
}
