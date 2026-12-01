//go:build linux && (amd64 || arm64)

package vaapi

import (
	"github.com/oops1/go.264/internal/bits"
	"github.com/oops1/go.264/internal/nal"
	"github.com/oops1/go.264/internal/syntax"
)

const constraintSet1 = 0x40

func (e *Encoder) sequenceParameterSet() *syntax.SPS {
	sps := &syntax.SPS{
		ProfileIDC:                  profileIDC(e.profile),
		LevelIDC:                    e.levelIDC,
		ChromaFormatIDC:             1,
		Log2MaxFrameNumMinus4:       log2MaxFrameNumM4,
		PicOrderCntType:             0,
		Log2MaxPicOrderCntLsbMinus4: log2MaxPicOrderCntLsbM4,
		MaxNumRefFrames:             maxNumRefFrames,
		PicWidthInMbsMinus1:         uint32(e.mbWidth - 1),
		PicHeightInMapUnitsMinus1:   uint32(e.mbHeight - 1),
		FrameMbsOnly:                true,
		Direct8x8Inference:          true,
	}
	if e.baseline {
		sps.ConstraintSet = constraintSet1
	}
	if e.alignedWidth != e.width || e.alignedHeight != e.height {
		sps.FrameCropping = true
		sps.FrameCropRightOffset = uint32(e.alignedWidth-e.width) / 2
		sps.FrameCropBottomOffset = uint32(e.alignedHeight-e.height) / 2
	}
	sps.RestrictBitstream(0)
	return sps
}

func (e *Encoder) pictureParameterSet() *syntax.PPS {
	return &syntax.PPS{
		CABAC:                          !e.baseline,
		PicInitQPMinus26:               int32(e.qp) - 26,
		DeblockingFilterControlPresent: true,
	}
}

func (e *Encoder) ensureParameterSets() error {
	if e.headers != nil {
		return nil
	}
	sps := e.sequenceParameterSet()
	spsRBSP, err := syntax.WriteSPS(sps)
	if err != nil {
		return err
	}
	pps := e.pictureParameterSet()
	ppsRBSP, err := syntax.WritePPS(pps, func(uint32) *syntax.SPS { return sps })
	if err != nil {
		return err
	}
	e.sps = sps
	e.pps = pps
	e.spsAnnexB = nal.AppendAnnexB(nil, nal.Unit{Header: nal.Header{RefIDC: 3, Type: nal.TypeSPS}, RBSP: spsRBSP}, true)
	e.ppsAnnexB = nal.AppendAnnexB(nil, nal.Unit{Header: nal.Header{RefIDC: 3, Type: nal.TypePPS}, RBSP: ppsRBSP}, true)
	out := make([]byte, 0, len(e.spsAnnexB)+len(e.ppsAnnexB))
	out = append(out, e.spsAnnexB...)
	out = append(out, e.ppsAnnexB...)
	e.headers = out
	return nil
}

func (e *Encoder) parameterSets() ([]byte, error) {
	if err := e.ensureParameterSets(); err != nil {
		return nil, err
	}
	return e.headers, nil
}

func (e *Encoder) packedSliceHeader(isIDR bool) ([]byte, uint32, error) {
	if err := e.ensureParameterSets(); err != nil {
		return nil, 0, err
	}
	w := bits.NewWriterSize(32)
	// Annex-B 4-byte start code.
	w.WriteBits(0x00000001, 32)
	var nalHeader uint32
	h := &syntax.SliceHeader{
		FirstMBInSlice: 0,
		PPSID:          0,
		FrameNum:       e.frameNum,
		PicOrderCntLsb: uint32(e.picOrderCnt()),
	}
	if isIDR {
		nalHeader = (3 << 5) | uint32(nal.TypeSliceIDR)
		h.SliceType = syntax.SliceI
		h.IDR = true
		h.IDRPicID = uint32(e.idrPicID)
		h.NalRefIDC = 3
	} else {
		nalHeader = (2 << 5) | uint32(nal.TypeSliceNonIDR)
		h.SliceType = syntax.SliceP
		h.NalRefIDC = 2
	}
	w.WriteBits(nalHeader, 8)
	if err := syntax.WriteSliceHeader(w, h, e.sps, e.pps); err != nil {
		return nil, 0, err
	}
	return w.Bytes(), uint32(w.BitsWritten()), nil
}

func carriesParameterSets(pkt []byte) bool {
	sps, pps := false, false
	for _, u := range nal.SplitAnnexB(pkt) {
		if len(u) == 0 {
			continue
		}
		switch nal.Type(u[0] & 0x1f) {
		case nal.TypeSPS:
			sps = true
		case nal.TypePPS:
			pps = true
		}
	}
	return sps && pps
}

func (e *Encoder) withParameterSets(pkt []byte, isIDR bool) ([]byte, error) {
	if !isIDR || carriesParameterSets(pkt) {
		return pkt, nil
	}
	hdrs, err := e.parameterSets()
	if err != nil {
		return nil, err
	}
	out := make([]byte, 0, len(hdrs)+len(pkt))
	out = append(out, hdrs...)
	return append(out, pkt...), nil
}
