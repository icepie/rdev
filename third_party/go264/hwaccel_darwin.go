//go:build darwin && (amd64 || arm64)

package go264

import (
	"errors"

	"github.com/oops1/go.264/internal/hwaccel"
	"github.com/oops1/go.264/internal/hwaccel/videotoolbox"
)

const videoToolboxBackend = "videotoolbox"

func init() {
	hwaccel.Register(hwaccel.Backend{
		Name:             videoToolboxBackend,
		ProbeEncode:      openVideoToolboxEncoder,
		ProbeEncodeError: openVideoToolboxEncoderError,
	})
}

func openVideoToolboxEncoder(p hwaccel.EncoderParams) (hwaccel.Encoder, bool) {
	enc, err := openVideoToolboxEncoderError(p)
	if err != nil {
		return nil, false
	}
	return enc, true
}

func openVideoToolboxEncoderError(p hwaccel.EncoderParams) (hwaccel.Encoder, error) {
	if !videotoolbox.Loaded() {
		return nil, errors.New("VideoToolbox framework is not available")
	}
	num, den := p.FPSNum, p.FPSDen
	if num <= 0 || den <= 0 {
		num, den = 30, 1
	}
	encoder, err := videotoolbox.Open(videotoolbox.Config{
		Width:                p.Width,
		Height:               p.Height,
		FPSNum:               num,
		FPSDen:               den,
		GOPSize:              p.GOPSize,
		QP:                   hwaccel.ConstantQP(p.QP),
		BitrateBitsPerSecond: p.BitrateKbps * 1000,
	})
	if err != nil {
		return nil, err
	}
	return encoder, nil
}
