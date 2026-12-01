package videotoolbox

import (
	"bytes"
	"testing"
)

func TestAVCCToAnnexBPrefixesParameterSetsForIDR(t *testing.T) {
	avcc := []byte{
		0, 0, 0, 2, 0x65, 0x88,
		0, 0, 0, 3, 0x06, 0x01, 0x02,
	}
	sps := []byte{0x67, 0x42, 0x00, 0x1f}
	pps := []byte{0x68, 0xce, 0x06, 0xe2}
	got, err := avccToAnnexB(avcc, 4, sps, pps)
	if err != nil {
		t.Fatal(err)
	}
	want := []byte{
		0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1f,
		0, 0, 0, 1, 0x68, 0xce, 0x06, 0xe2,
		0, 0, 0, 1, 0x65, 0x88,
		0, 0, 0, 1, 0x06, 0x01, 0x02,
	}
	if !bytes.Equal(got, want) {
		t.Fatalf("Annex-B packet = %x, want %x", got, want)
	}
}

func TestAVCCToAnnexBDoesNotPrefixParameterSetsForPFrame(t *testing.T) {
	avcc := []byte{0, 2, 0x41, 0x9a}
	got, err := avccToAnnexB(avcc, 2, []byte{0x67}, []byte{0x68})
	if err != nil {
		t.Fatal(err)
	}
	want := []byte{0, 0, 0, 1, 0x41, 0x9a}
	if !bytes.Equal(got, want) {
		t.Fatalf("Annex-B packet = %x, want %x", got, want)
	}
}

func TestAVCCToAnnexBRejectsMalformedPacket(t *testing.T) {
	for _, test := range []struct {
		name       string
		data       []byte
		lengthSize int
	}{
		{name: "length size", data: []byte{1}, lengthSize: 0},
		{name: "truncated length", data: []byte{0, 0}, lengthSize: 4},
		{name: "zero NAL", data: []byte{0, 0, 0, 0}, lengthSize: 4},
		{name: "short NAL", data: []byte{0, 0, 0, 4, 0x65}, lengthSize: 4},
	} {
		t.Run(test.name, func(t *testing.T) {
			if _, err := avccToAnnexB(test.data, test.lengthSize); err == nil {
				t.Fatal("malformed packet was accepted")
			}
		})
	}
}
