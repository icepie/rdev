package go264

import (
	"testing"

	"github.com/oops1/go.264/internal/nal"
)

func TestVideoToolboxIsRegistered(t *testing.T) {
	for _, name := range Backends() {
		if name == videoToolboxBackend {
			return
		}
	}
	t.Fatalf("the VideoToolbox backend is absent from %v", Backends())
}

func TestVideoToolboxProducesHardwareH264(t *testing.T) {
	const width, height = 128, 96
	encoder, err := NewEncoder(EncoderConfig{
		Width:     width,
		Height:    height,
		FPSNum:    30,
		FPSDen:    1,
		GOPSize:   30,
		QP:        26,
		RefFrames: 1,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer encoder.Close()
	if encoder.Backend() != videoToolboxBackend {
		t.Skipf("VideoToolbox hardware encoder unavailable; selected %s", encoder.Backend())
	}

	frame := make([]byte, width*height*3/2)
	for i := 0; i < width*height; i++ {
		frame[i] = byte(16 + i%220)
	}
	for i := width * height; i < len(frame); i++ {
		frame[i] = 128
	}
	packet, err := encoder.Encode(frame)
	if err != nil {
		t.Fatal(err)
	}
	haveSPS, havePPS, haveIDR := videoToolboxPacketTypes(packet)
	if !haveSPS || !havePPS || !haveIDR {
		t.Fatalf("first VideoToolbox packet lacks SPS/PPS/IDR: SPS=%v PPS=%v IDR=%v (%x)", haveSPS, havePPS, haveIDR, packet)
	}
	if headers, err := encoder.Headers(); err != nil || len(headers) == 0 {
		t.Fatalf("VideoToolbox headers unavailable after first frame: len=%d err=%v", len(headers), err)
	}
	for frameIndex := 1; frameIndex < 8; frameIndex++ {
		frame[frameIndex%len(frame)]++
		if packet, err = encoder.Encode(frame); err != nil || len(packet) == 0 {
			t.Fatalf("frame %d: len=%d err=%v", frameIndex, len(packet), err)
		}
	}
	encoder.ForceKeyFrame()
	packet, err = encoder.Encode(frame)
	if err != nil {
		t.Fatal(err)
	}
	_, _, haveIDR = videoToolboxPacketTypes(packet)
	if !haveIDR {
		t.Fatalf("forced VideoToolbox packet is not an IDR: %x", packet)
	}
}

func videoToolboxPacketTypes(packet []byte) (haveSPS, havePPS, haveIDR bool) {
	for _, unit := range nal.SplitAnnexB(packet) {
		if len(unit) == 0 {
			continue
		}
		switch nal.Type(unit[0] & 0x1f) {
		case nal.TypeSPS:
			haveSPS = true
		case nal.TypePPS:
			havePPS = true
		case nal.TypeSliceIDR:
			haveIDR = true
		}
	}
	return haveSPS, havePPS, haveIDR
}
