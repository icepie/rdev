package mf

import (
	"sync/atomic"
	"time"
	"unsafe"
)

const hundredNanosecondsPerSecond = 10000000

const (
	asyncSettle           = 100 * time.Millisecond
	lowLatencyOutputGrace = 8 * time.Millisecond
)

type Encoder struct {
	name       string
	hardware   bool
	async      bool
	lowLatency bool
	inputIYUV  bool

	manager   *deviceManager
	transform *Transform
	gen       *eventGenerator
	inStream  uint32
	outStream uint32

	width  int
	height int
	stride int
	nv12   []byte

	providesSamples bool
	outSize         int
	outAlign        int

	frameDuration int64
	nextTime      int64

	credit            int
	ready             [][]byte
	started           bool
	drained           bool
	drainAcknowledged bool
	forceKey          atomic.Bool

	thread *comThread
}

func (e *Encoder) Name() string { return e.name }

func (e *Encoder) Hardware() bool { return e.hardware }

func (e *Encoder) ForceKeyFrame() { e.forceKey.Store(true) }

func OpenEncoder(f EncoderFormat, wantHardware bool) (*Encoder, error) {
	if f.Width <= 0 || f.Height <= 0 || f.Width%2 != 0 || f.Height%2 != 0 {
		return nil, &Error{Op: "OpenEncoder needs even positive dimensions", Code: sOK}
	}
	if f.FPSNum <= 0 || f.FPSDen <= 0 {
		return nil, &Error{Op: "OpenEncoder needs a positive frame rate", Code: sOK}
	}
	thread := newCOMThread()
	var enc *Encoder
	var err error
	thread.run(func() { enc, err = openEncoderHere(f, wantHardware) })
	if err != nil {
		thread.stop()
		return nil, err
	}
	enc.thread = thread
	return enc, nil
}

func activateTransform(act unknown) (*Transform, error) {
	var obj unsafe.Pointer
	code := hr(act.p, activateActivateObject,
		uintptr(unsafe.Pointer(&IIDIMFTransform)), uintptr(unsafe.Pointer(&obj)))
	if err := check("IMFActivate::ActivateObject", code); err != nil {
		return nil, err
	}
	return &Transform{obj: unknown{obj}}, nil
}

func openEncoderHere(f EncoderFormat, wantHardware bool) (*Encoder, error) {
	if err := Startup(); err != nil {
		return nil, err
	}

	_, outInfo := H264EncoderTypes()
	flags := uint32(enumAllTransforms)
	if wantHardware {
		flags = enumHardwareTransforms
	}

	var opened *Encoder
	var lastErr error
	enumErr := enumActivatesWithFlags(MFTCategoryVideoEncoder, flags, nil, &outInfo, func(act unknown) bool {
		d := describeActivate(act)
		if wantHardware {
			d.Hardware = true
		}
		if wantHardware && !d.Hardware {
			return true
		}

		tryMode := func(attachD3D bool) (*Encoder, bool, error) {
			transform, err := activateTransform(act)
			if err != nil {
				return nil, false, err
			}
			e := &Encoder{
				name:       d.Name,
				hardware:   d.Hardware,
				lowLatency: f.LowLatency,
				transform:  transform,
				width:      f.Width,
				height:     f.Height,
				stride:     f.Width,
			}
			d3dAware := e.isDirect3DAware()
			if err := e.configure(f, attachD3D); err != nil {
				e.closeTransformOnly()
				return nil, d3dAware, err
			}
			return e, d3dAware, nil
		}

		enc, d3dAware, err := tryMode(false)
		if err == nil {
			opened = enc
			return false
		}
		lastErr = err
		if d3dAware && d3d11Available() {
			if enc2, _, err2 := tryMode(true); err2 == nil {
				opened = enc2
				return false
			} else {
				lastErr = err2
			}
		}
		return true
	})
	if enumErr != nil {
		Shutdown()
		return nil, enumErr
	}
	if opened == nil {
		Shutdown()
		if lastErr != nil {
			return nil, lastErr
		}
		return nil, &Error{Op: "MFTEnumEx found no usable hardware H.264 encoder", Code: sOK}
	}
	return opened, nil
}

func (e *Encoder) isDirect3DAware() bool {
	attrs, err := e.transform.Attributes()
	if err != nil {
		return false
	}
	defer attrs.release()
	v, ok := attributeUint32(attrs, &MFSAD3D11Aware)
	return ok && v != 0
}

func (e *Encoder) attachDirect3D() error {
	manager, err := newDeviceManager()
	if err != nil {
		return err
	}
	if err := e.transform.ProcessMessage(MFTMessageSetD3DManager, uintptr(manager.obj.p)); err != nil {
		manager.release()
		return err
	}
	e.manager = manager
	return nil
}

func (e *Encoder) setOutputType(f EncoderFormat) error {
	profiles := []uint32{f.Profile, AVEncH264VProfileMain, AVEncH264VProfileBase, AVEncH264VProfileHigh, 0}
	var lastErr error
	seen := make(map[uint32]bool, len(profiles))
	for _, profile := range profiles {
		if seen[profile] {
			continue
		}
		seen[profile] = true
		outType, err := f.OutputTypeWithProfile(profile)
		if err != nil {
			lastErr = err
			continue
		}
		err = e.transform.SetOutputType(e.outStream, outType.obj.p, 0)
		outType.Release()
		if err == nil {
			return nil
		}
		lastErr = err
	}
	return lastErr
}

func (e *Encoder) setInputType(f EncoderFormat) error {
	for _, cand := range []struct {
		subtype GUID
		iyuv    bool
	}{
		{MFVideoFormatNV12, false},
		{MFVideoFormatIYUV, true},
	} {
		inType, err := f.InputTypeWithSubtype(cand.subtype)
		if err != nil {
			continue
		}
		err = e.transform.SetInputType(e.inStream, inType.obj.p, 0)
		inType.Release()
		if err == nil {
			e.inputIYUV = cand.iyuv
			return nil
		}
	}

	// Fallback: negotiate from the MFT's advertised available input types.
	var lastErr error
	for i := uint32(0); ; i++ {
		raw, code := e.transform.InputAvailableType(e.inStream, i)
		if code == MFENoMoreTypes {
			break
		}
		if err := check("IMFTransform::GetInputAvailableType", code); err != nil {
			lastErr = err
			break
		}
		mt := &MediaType{obj: unknown{raw}}
		subtype, err := mt.GUID(&MFMTSubtype)
		if err != nil || (subtype != MFVideoFormatNV12 && subtype != MFVideoFormatIYUV) {
			mt.Release()
			continue
		}
		_ = mt.SetSize(&MFMTFrameSize, uint32(f.Width), uint32(f.Height))
		_ = mt.SetRatio(&MFMTFrameRate, uint32(f.FPSNum), uint32(f.FPSDen))
		_ = mt.SetUint32(&MFMTInterlaceMode, MFVideoInterlaceProgressive)
		_ = mt.SetRatio(&MFMTPixelAspectRatio, 1, 1)
		err = e.transform.SetInputType(e.inStream, mt.obj.p, 0)
		mt.Release()
		if err == nil {
			e.inputIYUV = subtype == MFVideoFormatIYUV
			return nil
		}
		lastErr = err
	}
	if lastErr != nil {
		return lastErr
	}
	return &Error{Op: "IMFTransform::SetInputType found no accepted NV12/IYUV input type", Code: MFEInvalidMediaType}
}

func (e *Encoder) refreshOutputStreamInfo() error {
	info, err := e.transform.OutputStreamInfo(e.outStream)
	if err != nil {
		return err
	}
	e.providesSamples = info.DwFlags&(outputStreamProvidesSamples|outputStreamCanProvideSamples) != 0
	e.outSize = int(info.CbSize)
	if e.outSize == 0 {
		e.outSize = e.width * e.height * 3 / 2
	}
	e.outAlign = int(info.CbAlignment)
	return nil
}

func (e *Encoder) configure(f EncoderFormat, attachD3D bool) error {
	if err := e.transform.Unlock(); err != nil {
		return err
	}
	e.async = e.transform.IsAsync()
	if attachD3D {
		if err := e.attachDirect3D(); err != nil {
			return err
		}
	}

	in, out, err := e.transform.StreamIDs()
	if err != nil {
		return err
	}
	e.inStream, e.outStream = in, out

	e.transform.configureStreamingOptions(f.LowLatency, f.GOPSize)
	qpApplied := false
	var qpErr error
	if f.QP > 0 {
		if err := e.transform.setConstantQuantiser(f.QP); err == nil {
			qpApplied = true
		} else {
			qpErr = err
		}
	}

	if err := e.setOutputType(f); err != nil {
		return err
	}
	if err := e.setInputType(f); err != nil {
		return err
	}

	// Retry ICodecAPI properties after media types are set for drivers that
	// require output/input types to be configured first.
	e.transform.configureStreamingOptions(f.LowLatency, f.GOPSize)
	if f.QP > 0 && !qpApplied {
		if err := e.transform.setConstantQuantiser(f.QP); err != nil {
			if !f.AllowBitrateFallback {
				if qpErr != nil {
					return qpErr
				}
				return err
			}
		}
	}

	if err := e.refreshOutputStreamInfo(); err != nil {
		return err
	}

	if e.async {
		gen, err := e.transform.eventGenerator()
		if err != nil {
			return err
		}
		e.gen = gen
	}

	if !e.inputIYUV {
		e.nv12 = make([]byte, NV12Size(e.stride, e.height))
	}
	e.frameDuration = int64(f.FPSDen) * hundredNanosecondsPerSecond / int64(f.FPSNum)

	if err := e.transform.ProcessMessage(MFTMessageNotifyBeginStreaming, 0); err != nil {
		return err
	}
	if err := e.transform.ProcessMessage(MFTMessageNotifyStartOfStream, 0); err != nil {
		return err
	}
	e.started = true
	return nil
}

func (e *Encoder) newInputSample(i420 []byte) (*Sample, error) {
	var payload []byte
	if e.inputIYUV {
		payload = i420[:I420Size(e.width, e.height)]
	} else {
		I420ToNV12(e.nv12, e.stride, i420, e.width, e.height)
		payload = e.nv12
	}
	sample, err := NewSample()
	if err != nil {
		return nil, err
	}
	buf, err := NewMemoryBuffer(len(payload))
	if err != nil {
		sample.Release()
		return nil, err
	}
	defer buf.Release()
	if err := buf.Write(payload); err != nil {
		sample.Release()
		return nil, err
	}
	if err := sample.AddBuffer(buf); err != nil {
		sample.Release()
		return nil, err
	}
	if err := sample.SetTime(e.nextTime); err != nil {
		sample.Release()
		return nil, err
	}
	if err := sample.SetDuration(e.frameDuration); err != nil {
		sample.Release()
		return nil, err
	}
	e.nextTime += e.frameDuration
	return sample, nil
}

func (e *Encoder) pushFrame(i420 []byte) error {
	sample, err := e.newInputSample(i420)
	if err != nil {
		return err
	}
	defer sample.Release()
	code := e.transform.ProcessInput(e.inStream, sample.obj.p)
	return check("IMFTransform::ProcessInput", code)
}

func (e *Encoder) pullOutput() error {
	var buffers [1]MFTOutputDataBuffer
	buffers[0].DwStreamID = e.outStream

	var owned *Sample
	if !e.providesSamples {
		sample, err := NewSample()
		if err != nil {
			return err
		}
		buf, err := NewAlignedMemoryBuffer(e.outSize, e.outAlign)
		if err != nil {
			sample.Release()
			return err
		}
		if err := sample.AddBuffer(buf); err != nil {
			buf.Release()
			sample.Release()
			return err
		}
		buf.Release()
		owned = sample
		buffers[0].PSample = sample.obj.p
	}

	_, code := e.transform.ProcessOutput(buffers[:])
	produced := buffers[0].PSample

	if code == MFETransformNeedMoreInput {
		owned.Release()
		return nil
	}
	if code == MFETransformStreamChange {
		owned.Release()
		_ = e.refreshOutputStreamInfo()
		return nil
	}

	if err := check("IMFTransform::ProcessOutput", code); err != nil {
		owned.Release()
		return err
	}

	sample := owned
	if sample == nil {
		if produced == nil {
			return nil
		}
		sample = &Sample{obj: unknown{produced}}
	}
	defer sample.Release()
	if buffers[0].PEvents != nil {
		(unknown{buffers[0].PEvents}).release()
	}

	buf, err := sample.ConvertToContiguousBuffer()
	if err != nil {
		return err
	}
	defer buf.Release()
	n, err := buf.CurrentLength()
	if err != nil {
		return err
	}
	if n == 0 {
		return nil
	}
	out := make([]byte, n)
	if _, err := buf.Read(out); err != nil {
		return err
	}
	e.ready = append(e.ready, out)
	return nil
}

func (e *Encoder) pumpEvent(wait bool) (bool, error) {
	ev, ok, err := e.gen.next(wait)
	if err != nil || !ok {
		return false, err
	}
	switch ev.kind {
	case transformEventNeedInput:
		e.credit++
	case transformEventHaveOutput:
		if err := e.pullOutput(); err != nil {
			return false, err
		}
	case transformEventDrainComplete:
		e.drainAcknowledged = true
	}
	return true, nil
}

func (e *Encoder) drainQueuedEvents() error {
	for {
		more, err := e.pumpEvent(false)
		if err != nil || !more {
			return err
		}
	}
}

func (e *Encoder) take() [][]byte {
	out := e.ready
	e.ready = nil
	return out
}

func (e *Encoder) encodeHere(i420 []byte) ([][]byte, error) {
	if e.transform == nil {
		return nil, &Error{Op: "Encode on a closed encoder", Code: sOK}
	}
	if len(i420) < I420Size(e.width, e.height) {
		return nil, &Error{Op: "Encode was given a short frame", Code: sOK}
	}
	if !e.async {
		if e.forceKey.Swap(false) {
			_ = e.transform.forceKeyFrame()
		}
		if err := e.pushFrame(i420); err != nil {
			return nil, err
		}
		for {
			before := len(e.ready)
			if err := e.pullOutput(); err != nil {
				return nil, err
			}
			if len(e.ready) == before {
				break
			}
		}
		return e.take(), nil
	}

	for e.credit == 0 {
		if _, err := e.pumpEvent(true); err != nil {
			return nil, err
		}
	}
	e.credit--
	if e.forceKey.Swap(false) {
		_ = e.transform.forceKeyFrame()
	}
	if err := e.pushFrame(i420); err != nil {
		return nil, err
	}
	if err := e.drainQueuedEvents(); err != nil {
		return nil, err
	}
	for len(e.ready) == 0 && e.credit == 0 {
		if _, err := e.pumpEvent(true); err != nil {
			return nil, err
		}
	}
	if len(e.ready) == 0 && e.lowLatency && e.credit > 0 {
		deadline := time.Now().Add(lowLatencyOutputGrace)
		for len(e.ready) == 0 && time.Now().Before(deadline) {
			more, err := e.pumpEvent(false)
			if err != nil {
				return nil, err
			}
			if !more {
				time.Sleep(250 * time.Microsecond)
			}
		}
	}
	return e.take(), nil
}

func (e *Encoder) drainHere() ([][]byte, error) {
	if e.transform == nil || e.drained {
		return nil, nil
	}
	if e.async && e.gen == nil {
		return nil, nil
	}
	e.drained = true
	if err := e.transform.ProcessMessage(MFTMessageNotifyEndOfStream, 0); err != nil {
		return nil, err
	}
	if err := e.transform.ProcessMessage(MFTMessageCommandDrain, 0); err != nil {
		return nil, err
	}
	if !e.async {
		for {
			before := len(e.ready)
			if err := e.pullOutput(); err != nil {
				return nil, err
			}
			if len(e.ready) == before {
				break
			}
		}
		return e.take(), nil
	}
	for !e.drainAcknowledged {
		more, err := e.pumpEvent(true)
		if err != nil {
			return nil, err
		}
		if !more {
			break
		}
	}
	return e.take(), nil
}

func (e *Encoder) discardPendingEvents() {
	if e.gen == nil {
		return
	}
	for i := 0; i < 1024; i++ {
		if _, ok, err := e.gen.next(false); err != nil || !ok {
			return
		}
	}
}

func (e *Encoder) closeTransformOnly() error {
	if e.transform == nil {
		return nil
	}
	if e.gen != nil && e.gen.abandoned {
		e.gen, e.ready, e.transform = nil, nil, nil
		e.manager.release()
		e.manager = nil
		return nil
	}
	var drainErr error
	if e.started {
		_, drainErr = e.drainHere()
		if e.gen != nil && e.gen.abandoned {
			e.gen, e.ready, e.transform = nil, nil, nil
			e.manager.release()
			e.manager = nil
			return drainErr
		}
		e.transform.ProcessMessage(MFTMessageCommandFlush, 0)
		e.discardPendingEvents()
		e.transform.ProcessMessage(MFTMessageNotifyEndOfStream, 0)
		e.transform.ProcessMessage(MFTMessageNotifyEndStreaming, 0)
		if e.gen != nil {
			time.Sleep(asyncSettle)
			e.gen.shutdownTransform()
		}
	} else if e.gen != nil {
		e.gen.shutdownTransform()
	}
	e.gen.release()
	e.gen = nil
	e.ready = nil
	e.transform.Release()
	e.transform = nil
	e.manager.release()
	e.manager = nil
	return drainErr
}

func (e *Encoder) closeHere() error {
	if e.transform == nil {
		return nil
	}
	drainErr := e.closeTransformOnly()
	if err := Shutdown(); err != nil {
		return err
	}
	return drainErr
}

func (e *Encoder) Encode(i420 []byte) (out [][]byte, err error) {
	e.thread.run(func() { out, err = e.encodeHere(i420) })
	return out, err
}

func (e *Encoder) Drain() (out [][]byte, err error) {
	e.thread.run(func() { out, err = e.drainHere() })
	return out, err
}

func (e *Encoder) Close() error {
	var err error
	e.thread.run(func() { err = e.closeHere() })
	e.thread.stop()
	e.thread = nil
	return err
}
