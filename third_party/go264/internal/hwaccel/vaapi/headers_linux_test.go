//go:build linux && (amd64 || arm64)

package vaapi

import (
	"bytes"
	"testing"

	"github.com/oops1/go.264/internal/nal"
	"github.com/oops1/go.264/internal/syntax"
)

func headerTestEncoder(profile Profile, baseline bool, width, height int) *Encoder {
	aw, ah := mbAlign(width), mbAlign(height)
	return &Encoder{profile: profile, baseline: baseline, levelIDC: 31, qp: 22,
		width: width, height: height, alignedWidth: aw, alignedHeight: ah,
		mbWidth: aw / 16, mbHeight: ah / 16}
}

func parsedParameterSets(t *testing.T, hdrs []byte) (*syntax.SPS, *syntax.PPS) {
	t.Helper()
	var sps *syntax.SPS
	var pps *syntax.PPS
	for _, ebsp := range nal.SplitAnnexB(hdrs) {
		u, err := nal.Parse(ebsp)
		if err != nil {
			t.Fatal(err)
		}
		switch u.Header.Type {
		case nal.TypeSPS:
			if sps, err = syntax.ParseSPS(u.RBSP); err != nil {
				t.Fatal(err)
			}
		case nal.TypePPS:
			if pps, err = syntax.ParsePPS(u.RBSP, func(uint32) *syntax.SPS { return sps }); err != nil {
				t.Fatal(err)
			}
		}
	}
	if sps == nil || pps == nil {
		t.Fatal("the headers do not hold both parameter sets")
	}
	return sps, pps
}

func TestTheParameterSetsSayWhatTheDriverIsTold(t *testing.T) {
	for _, c := range []struct {
		name     string
		profile  Profile
		baseline bool
		w, h     int
		idc      uint8
	}{
		{"main, macroblock aligned", ProfileH264Main, false, 1008, 800, syntax.ProfileMain},
		{"high, cropped", ProfileH264High, false, 1920, 1080, syntax.ProfileHigh},
		{"constrained baseline", ProfileH264ConstrainedBaseline, true, 640, 368, syntax.ProfileBaseline},
	} {
		t.Run(c.name, func(t *testing.T) {
			e := headerTestEncoder(c.profile, c.baseline, c.w, c.h)
			hdrs, err := e.parameterSets()
			if err != nil {
				t.Fatal(err)
			}
			sps, pps := parsedParameterSets(t, hdrs)
			if sps.ProfileIDC != c.idc || sps.LevelIDC != e.levelIDC {
				t.Fatalf("profile %d level %d, want %d and %d", sps.ProfileIDC, sps.LevelIDC, c.idc, e.levelIDC)
			}
			if c.baseline && sps.ConstraintSet&constraintSet1 == 0 {
				t.Fatal("constrained baseline without constraint_set1_flag")
			}
			if sps.Log2MaxFrameNumMinus4 != log2MaxFrameNumM4 || sps.PicOrderCntType != 0 ||
				sps.Log2MaxPicOrderCntLsbMinus4 != log2MaxPicOrderCntLsbM4 {
				t.Fatal("the frame number or picture order count widths differ from the sequence buffer")
			}
			if sps.MaxNumRefFrames != maxNumRefFrames || !sps.FrameMbsOnly || !sps.Direct8x8Inference {
				t.Fatal("the reference count or frame flags differ from the sequence buffer")
			}
			if !sps.VUIPresent || !sps.VUI.BitstreamRestriction || sps.VUI.MaxNumReorderFrames != 0 ||
				sps.VUI.MaxDecFrameBuffering != maxNumRefFrames {
				t.Fatal("the sequence leaves a decoder to hold frames back for reordering the I and P pictures never need")
			}
			if sps.CroppedWidth() != c.w || sps.CroppedHeight() != c.h {
				t.Fatalf("the sequence describes %dx%d, want %dx%d", sps.CroppedWidth(), sps.CroppedHeight(), c.w, c.h)
			}
			if pps.CABAC == c.baseline {
				t.Fatalf("entropy coding CABAC=%v for baseline=%v, which is not what the picture buffer says", pps.CABAC, c.baseline)
			}
			if pps.PicInitQPMinus26 != int32(e.qp)-26 || !pps.DeblockingFilterControlPresent {
				t.Fatal("the initial quantiser or deblocking control differs from the picture buffer")
			}
			if pps.NumRefIdxL0DefaultActiveMinus1 != 0 || pps.WeightedPred || pps.Transform8x8Mode {
				t.Fatal("the picture parameter set claims a tool the picture buffer does not enable")
			}
		})
	}
}

func TestParameterSetsGoInFrontOfAnIDRThatHasNone(t *testing.T) {
	e := headerTestEncoder(ProfileH264Main, false, 176, 144)
	hdrs, _ := e.parameterSets()
	idr := []byte{0, 0, 0, 1, 0x65, 0x88, 0x84}
	got, err := e.withParameterSets(idr, true)
	if err != nil || !bytes.Equal(got, append(append([]byte(nil), hdrs...), idr...)) {
		t.Fatalf("an IDR without parameter sets came back as % x", got)
	}
	p := []byte{0, 0, 0, 1, 0x41, 0x9a}
	if got, _ := e.withParameterSets(p, false); !bytes.Equal(got, p) {
		t.Fatal("a P slice was given parameter sets")
	}
	withOwn := append(append([]byte(nil), hdrs...), idr...)
	if got, _ := e.withParameterSets(withOwn, true); !bytes.Equal(got, withOwn) {
		t.Fatal("an IDR that already carried parameter sets was given a second pair")
	}
}

func TestPackedSliceHeaderStartsWithValidNALAndParses(t *testing.T) {
	e := headerTestEncoder(ProfileH264Main, false, 1920, 1080)
	e.gopLength = 30
	for _, tc := range []struct {
		isIDR       bool
		frameNum    uint32
		idrPicID    uint16
		gopPos      int
		wantNALByte byte
	}{
		{true, 0, 0, 0, 0x65},
		{false, 1, 1, 1, 0x41},
		{false, 2, 1, 2, 0x41},
	} {
		e.frameNum = tc.frameNum
		e.idrPicID = tc.idrPicID
		e.gopPos = tc.gopPos
		data, bits, err := e.packedSliceHeader(tc.isIDR)
		if err != nil {
			t.Fatalf("packedSliceHeader(%v): %v", tc.isIDR, err)
		}
		if len(data) < 6 || data[0] != 0 || data[1] != 0 || data[2] != 0 || data[3] != 1 {
			t.Fatalf("packedSliceHeader(%v) missing start code: % x", tc.isIDR, data)
		}
		if data[4] != tc.wantNALByte {
			t.Fatalf("packedSliceHeader(%v) NAL header = 0x%02x, want 0x%02x", tc.isIDR, data[4], tc.wantNALByte)
		}
		if bits <= 40 || int((bits+7)/8) != len(data) {
			t.Fatalf("packedSliceHeader(%v) bit length = %d for %d bytes", tc.isIDR, bits, len(data))
		}
	}
}

func TestSelectRateControlPrefersCQPThenFallbacks(t *testing.T) {
	if got := selectRateControl(RCCQP | RCVBR | RCCBR); got != RCCQP {
		t.Fatalf("selectRateControl(CQP|VBR|CBR) = 0x%x, want CQP", got)
	}
	if got := selectRateControl(RCVBR | RCCBR); got != RCVBR {
		t.Fatalf("selectRateControl(VBR|CBR) = 0x%x, want VBR", got)
	}
	if got := selectRateControl(RCCBR); got != RCCBR {
		t.Fatalf("selectRateControl(CBR) = 0x%x, want CBR", got)
	}
	if got := selectRateControl(AttribNotSupported); got != RCCQP {
		t.Fatalf("selectRateControl(not supported) = 0x%x, want CQP default", got)
	}
}
