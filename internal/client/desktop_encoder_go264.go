package client

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"image"
	"sync/atomic"

	h264 "github.com/oops1/go.264"
)

const maxBufferedH264Frames = 16

type go264DesktopEncoder struct {
	encoder        *h264.Encoder
	backend        string
	fallbackReason string
	codecInfo      desktopCodecInfo
	i420           []byte
	width          int
	height         int
	bufferedFrames int
}

type desktopEncoderFallbackReporter interface {
	FallbackReason() string
}

type go264FallbackReasoner interface {
	HardwareFallbackReason() string
}

var go264HardwareDisabled atomic.Bool

func normalizeRequestedEncoderBackend(raw string) string {
	switch raw {
	case "mjpeg", "jpeg":
		return "mjpeg"
	case "cpu", "software":
		return "cpu"
	case "hardware", "nvenc", "vaapi", "videotoolbox", "mediafoundation":
		return "hardware"
	default:
		return "auto"
	}
}

func newDesktopEncoder(format, requestedBackend string, width, height, quality, fps int) desktopEncoder {
	mode := normalizeRequestedEncoderBackend(requestedBackend)
	if mode == "mjpeg" || format == desktopFormatMJPEG {
		return &mjpegEncoder{quality: quality}
	}
	if format == desktopFormatH264 || mode == "cpu" || mode == "hardware" {
		switch mode {
		case "cpu":
			if encoder, err := newSoftwareGo264DesktopEncoder(width, height, quality, fps); err == nil {
				return encoder
			}
		case "hardware":
			if encoder, err := openGo264DesktopEncoder(width, height, quality, fps, false, true); err == nil {
				return encoder
			}
		default:
			if encoder, err := newGo264DesktopEncoder(width, height, quality, fps); err == nil {
				return encoder
			}
		}
	}
	return &mjpegEncoder{quality: quality}
}

func newGo264DesktopEncoder(width, height, quality, fps int) (*go264DesktopEncoder, error) {
	return openGo264DesktopEncoder(width, height, quality, fps, false, false)
}

func newSoftwareGo264DesktopEncoder(width, height, quality, fps int) (*go264DesktopEncoder, error) {
	return openGo264DesktopEncoder(width, height, quality, fps, true, false)
}

func openGo264DesktopEncoder(width, height, quality, fps int, forceSoftware, ignoreHWDisable bool) (*go264DesktopEncoder, error) {
	disabledHardware := !forceSoftware && !ignoreHWDisable && go264HardwareDisabled.Load()
	forceSoftware = forceSoftware || disabledHardware
	if ignoreHWDisable && !forceSoftware {
		go264HardwareDisabled.Store(false)
	}
	config := h264.EncoderConfig{
		Width:               width,
		Height:              height,
		FPSNum:              fps,
		FPSDen:              1,
		GOPSize:             max(1, fps),
		QP:                  go264QP(quality),
		RefFrames:           1,
		MotionSearch:        h264.MotionSearchHalf,
		ModeDecision:        h264.ModeDecisionFast,
		RepeatParameterSets: true,
		ForceSoftware:       forceSoftware,
	}
	encoder, err := h264.NewEncoder(config)
	if err != nil {
		return nil, err
	}
	backend := encoder.Backend()
	fallbackReason := ""
	if disabledHardware {
		fallbackReason = "hardware encoder disabled after a prior encode failure"
	} else if reporter, ok := any(encoder).(go264FallbackReasoner); ok {
		fallbackReason = reporter.HardwareFallbackReason()
	}

	var codecInfo desktopCodecInfo
	headers, err := encoder.Headers()
	if err == nil {
		codecInfo, err = desktopAVCCodecInfo(headers)
	} else if errors.Is(err, h264.ErrHeadersUnavailable) {
		err = nil
	} else {
		encoder.Close()
		return nil, err
	}
	if err != nil {
		encoder.Close()
		return nil, err
	}
	return &go264DesktopEncoder{
		encoder:        encoder,
		backend:        backend,
		fallbackReason: fallbackReason,
		codecInfo:      codecInfo,
		i420:           make([]byte, width*height*3/2),
		width:          width,
		height:         height,
	}, nil
}

func (e *go264DesktopEncoder) Format() string              { return desktopFormatH264 }
func (e *go264DesktopEncoder) Backend() string             { return e.backend }
func (e *go264DesktopEncoder) FallbackReason() string      { return e.fallbackReason }
func (e *go264DesktopEncoder) CodecInfo() desktopCodecInfo { return e.codecInfo }
func (e *go264DesktopEncoder) Close() {
	if e.encoder != nil {
		e.encoder.Close()
		e.encoder = nil
	}
}

func (e *go264DesktopEncoder) Encode(frame *image.RGBA, out *bytes.Buffer) error {
	if e.encoder == nil {
		return h264.ErrClosed
	}
	if frame == nil || frame.Bounds().Dx() != e.width || frame.Bounds().Dy() != e.height {
		return fmt.Errorf("desktop h264 frame size is not %dx%d", e.width, e.height)
	}
	rgbaToI420(e.i420, frame)
	packet, err := e.encoder.Encode(e.i420)
	if err != nil {
		e.disableFailedHardware()
		return err
	}
	if len(packet) == 0 {
		e.bufferedFrames++
		if e.bufferedFrames > maxBufferedH264Frames {
			e.disableFailedHardware()
			return fmt.Errorf("desktop h264 encoder %s buffered %d frames without emitting output", e.backend, e.bufferedFrames)
		}
		return nil
	}
	e.bufferedFrames = 0
	if e.codecInfo.Codec == "" {
		headers, headerErr := e.encoder.Headers()
		if headerErr != nil {
			e.disableFailedHardware()
			return headerErr
		}
		e.codecInfo, headerErr = desktopAVCCodecInfo(headers)
		if headerErr != nil {
			e.disableFailedHardware()
			return headerErr
		}
	}
	return writeDesktopAVCCPayload(out, packet)
}

func (e *go264DesktopEncoder) disableFailedHardware() {
	if e.backend != "" && e.backend != "cpu" {
		go264HardwareDisabled.Store(true)
	}
}

func go264QP(quality int) int {
	if quality < 1 {
		quality = 1
	}
	if quality > 100 {
		quality = 100
	}
	// Smooth linear map: quality 100 -> QP 10 (near-lossless), 85 -> 15, 75 -> 18, 50 -> 26, 1 -> 42.
	qp := 42 - (quality*32)/100
	if qp < 10 {
		return 10
	}
	if qp > 42 {
		return 42
	}
	return qp
}

func rgbToYCbCr(r, g, b uint8) (uint8, uint8, uint8) {
	r1 := int32(r)
	g1 := int32(g)
	b1 := int32(b)

	yy := (19595*r1 + 38470*g1 + 7471*b1 + 1<<15) >> 16

	cb := -11056*r1 - 21712*g1 + 32768*b1 + 257<<15
	if uint32(cb)&0xff000000 == 0 {
		cb >>= 16
	} else {
		cb = ^(cb >> 31)
	}

	cr := 32768*r1 - 27440*g1 - 5328*b1 + 257<<15
	if uint32(cr)&0xff000000 == 0 {
		cr >>= 16
	} else {
		cr = ^(cr >> 31)
	}

	return uint8(yy), uint8(cb), uint8(cr)
}

func rgbaToI420(dst []byte, frame *image.RGBA) {
	bounds := frame.Bounds()
	width := bounds.Dx()
	height := bounds.Dy()
	lumaSize := width * height
	chromaWidth := width / 2
	yPlane := dst[:lumaSize]
	cbPlane := dst[lumaSize : lumaSize+lumaSize/4]
	crPlane := dst[lumaSize+lumaSize/4:]
	pix := frame.Pix
	stride := frame.Stride
	baseOffset := frame.PixOffset(bounds.Min.X, bounds.Min.Y)
	rowBytes := width * 4

	parallelDesktopRows(width*2, height/2, func(cy0, cy1 int) {
		for cy := cy0; cy < cy1; cy++ {
			y0 := cy * 2
			row0 := pix[baseOffset+y0*stride : baseOffset+y0*stride+rowBytes]
			row1 := pix[baseOffset+(y0+1)*stride : baseOffset+(y0+1)*stride+rowBytes]
			yRow0 := yPlane[y0*width : (y0+1)*width]
			yRow1 := yPlane[(y0+1)*width : (y0+2)*width]
			cbRow := cbPlane[cy*chromaWidth : (cy+1)*chromaWidth]
			crRow := crPlane[cy*chromaWidth : (cy+1)*chromaWidth]

			for cx := 0; cx < chromaWidth; cx++ {
				x0 := cx * 2
				p0 := x0 * 4
				p1 := p0 + 4

				r00, g00, b00 := row0[p0], row0[p0+1], row0[p0+2]
				r01, g01, b01 := row0[p1], row0[p1+1], row0[p1+2]
				r10, g10, b10 := row1[p0], row1[p0+1], row1[p0+2]
				r11, g11, b11 := row1[p1], row1[p1+1], row1[p1+2]
				if row0[p0+3]&row0[p1+3]&row1[p0+3]&row1[p1+3] != 255 {
					r00, g00, b00 = unpremultipliedRGBA(row0, p0)
					r01, g01, b01 = unpremultipliedRGBA(row0, p1)
					r10, g10, b10 = unpremultipliedRGBA(row1, p0)
					r11, g11, b11 = unpremultipliedRGBA(row1, p1)
				}

				y00, cb00, cr00 := rgbToYCbCr(r00, g00, b00)
				y01, cb01, cr01 := rgbToYCbCr(r01, g01, b01)
				y10, cb10, cr10 := rgbToYCbCr(r10, g10, b10)
				y11, cb11, cr11 := rgbToYCbCr(r11, g11, b11)

				yRow0[x0] = y00
				yRow0[x0+1] = y01
				yRow1[x0] = y10
				yRow1[x0+1] = y11
				cbRow[cx] = byte((uint16(cb00) + uint16(cb01) + uint16(cb10) + uint16(cb11) + 2) >> 2)
				crRow[cx] = byte((uint16(cr00) + uint16(cr01) + uint16(cr10) + uint16(cr11) + 2) >> 2)
			}
		}
	})
}

func unpremultipliedRGBA(pixels []byte, offset int) (r, g, b uint8) {
	r, g, b = pixels[offset], pixels[offset+1], pixels[offset+2]
	alpha := pixels[offset+3]
	if alpha == 0 {
		return 0, 0, 0
	}
	if alpha == 255 {
		return r, g, b
	}
	r = uint8(min(255, uint32(r)*255/uint32(alpha)))
	g = uint8(min(255, uint32(g)*255/uint32(alpha)))
	b = uint8(min(255, uint32(b)*255/uint32(alpha)))
	return r, g, b
}

func desktopAVCCodecInfo(annexB []byte) (desktopCodecInfo, error) {
	var sps, pps []byte
	err := eachAnnexBNAL(annexB, func(nal []byte) error {
		if len(nal) == 0 {
			return nil
		}
		switch nal[0] & 0x1f {
		case 7:
			sps = nal
		case 8:
			pps = nal
		}
		return nil
	})
	if err != nil {
		return desktopCodecInfo{}, err
	}
	if len(sps) < 4 || len(pps) == 0 || len(sps) > 0xffff || len(pps) > 0xffff {
		return desktopCodecInfo{}, errors.New("desktop h264 encoder returned invalid SPS/PPS")
	}

	description := make([]byte, 0, 11+len(sps)+len(pps))
	description = append(description, 1, sps[1], sps[2], sps[3], 0xff, 0xe1)
	description = binary.BigEndian.AppendUint16(description, uint16(len(sps)))
	description = append(description, sps...)
	description = append(description, 1)
	description = binary.BigEndian.AppendUint16(description, uint16(len(pps)))
	description = append(description, pps...)
	return desktopCodecInfo{
		Codec:       fmt.Sprintf("avc1.%02X%02X%02X", sps[1], sps[2], sps[3]),
		Description: description,
	}, nil
}

func writeDesktopAVCCPayload(out *bytes.Buffer, annexB []byte) error {
	flagOffset := out.Len()
	out.WriteByte(0)
	nalCount := 0
	keyframe := false
	err := eachAnnexBNAL(annexB, func(nal []byte) error {
		if len(nal) == 0 {
			return nil
		}
		if uint64(len(nal)) > uint64(^uint32(0)) {
			return errors.New("desktop h264 NAL unit is too large")
		}
		if nal[0]&0x1f == 5 {
			keyframe = true
		}
		var length [4]byte
		binary.BigEndian.PutUint32(length[:], uint32(len(nal)))
		out.Write(length[:])
		out.Write(nal)
		nalCount++
		return nil
	})
	if err != nil {
		return err
	}
	if nalCount == 0 {
		return errors.New("desktop h264 encoder returned no NAL units")
	}
	if keyframe {
		out.Bytes()[flagOffset] = 1
	}
	return nil
}

func eachAnnexBNAL(data []byte, visit func([]byte) error) error {
	start, prefix := annexBStartCode(data, 0)
	if start < 0 {
		return errors.New("desktop h264 encoder returned non-Annex-B data")
	}
	for {
		nalStart := start + prefix
		next, nextPrefix := annexBStartCode(data, nalStart)
		nalEnd := len(data)
		if next >= 0 {
			nalEnd = next
		}
		if nalEnd > nalStart {
			if err := visit(data[nalStart:nalEnd]); err != nil {
				return err
			}
		}
		if next < 0 {
			return nil
		}
		start, prefix = next, nextPrefix
	}
}

func annexBStartCode(data []byte, from int) (int, int) {
	for i := from; i+2 < len(data); i++ {
		if data[i] != 0 || data[i+1] != 0 {
			continue
		}
		if data[i+2] == 1 {
			return i, 3
		}
		if i+3 < len(data) && data[i+2] == 0 && data[i+3] == 1 {
			return i, 4
		}
	}
	return -1, 0
}
