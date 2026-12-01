//go:build darwin && (amd64 || arm64)

package videotoolbox

import (
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"unsafe"

	"github.com/ebitengine/purego"
)

const (
	codecH264              = 0x61766331 // 'avc1'
	pixelFormatNV12        = 0x34323076 // '420v'
	cfNumberSInt32Type     = 3
	encodeInfoFrameDropped = 1 << 1
)

type cmTime struct {
	Value     int64
	Timescale int32
	Flags     uint32
	Epoch     int64
}

type Config struct {
	Width                int
	Height               int
	FPSNum               int
	FPSDen               int
	GOPSize              int
	QP                   int
	BitrateBitsPerSecond int
}

type callbackResult struct {
	sequence uintptr
	packet   []byte
	err      error
}

type Encoder struct {
	mu sync.Mutex

	id           uintptr
	session      uintptr
	frameOptions uintptr
	forceKey     uintptr
	results      chan callbackResult

	width    int
	height   int
	fpsNum   int
	fpsDen   int
	sequence uintptr
	force    bool
	drained  bool
	closed   bool
}

var (
	loadOnce sync.Once
	loadErr  error

	cfDictionaryCreate func(uintptr, *uintptr, *uintptr, int64, uintptr, uintptr) uintptr
	cfNumberCreate     func(uintptr, int32, unsafe.Pointer) uintptr
	cfBooleanGetValue  func(uintptr) bool
	cfRelease          func(uintptr)

	vtCompressionSessionCreate                func(uintptr, int32, int32, uint32, uintptr, uintptr, uintptr, uintptr, uintptr, *uintptr) int32
	vtCompressionSessionInvalidate            func(uintptr)
	vtCompressionSessionGetPixelBufferPool    func(uintptr) uintptr
	vtCompressionSessionPrepareToEncodeFrames func(uintptr) int32
	vtCompressionSessionEncodeFrame           func(uintptr, uintptr, cmTime, cmTime, uintptr, uintptr, *uint32) int32
	vtCompressionSessionCompleteFrames        func(uintptr, cmTime) int32
	vtSessionSetProperty                      func(uintptr, uintptr, uintptr) int32
	vtSessionCopyProperty                     func(uintptr, uintptr, uintptr, *uintptr) int32

	cvPixelBufferPoolCreatePixelBuffer func(uintptr, uintptr, *uintptr) int32
	cvPixelBufferLockBaseAddress       func(uintptr, uint64) int32
	cvPixelBufferUnlockBaseAddress     func(uintptr, uint64) int32
	cvPixelBufferGetPlaneCount         func(uintptr) uintptr
	cvPixelBufferGetBaseAddressOfPlane func(uintptr, uintptr) uintptr
	cvPixelBufferGetWidthOfPlane       func(uintptr, uintptr) uintptr
	cvPixelBufferGetHeightOfPlane      func(uintptr, uintptr) uintptr
	cvPixelBufferGetBytesPerRowOfPlane func(uintptr, uintptr) uintptr

	cmSampleBufferDataIsReady                          func(uintptr) bool
	cmSampleBufferGetDataBuffer                        func(uintptr) uintptr
	cmSampleBufferGetFormatDescription                 func(uintptr) uintptr
	cmBlockBufferGetDataLength                         func(uintptr) uintptr
	cmBlockBufferGetDataPointer                        func(uintptr, uintptr, *uintptr, *uintptr, *uintptr) int32
	cmBlockBufferCopyDataBytes                         func(uintptr, uintptr, uintptr, unsafe.Pointer) int32
	cmVideoFormatDescriptionGetH264ParameterSetAtIndex func(uintptr, uintptr, *uintptr, *uintptr, *uintptr, *int32) int32

	cfTrue                            uintptr
	cfFalse                           uintptr
	cfTypeDictionaryKeyCallbacks      uintptr
	cfTypeDictionaryValueCallbacks    uintptr
	keyRequireHardware                uintptr
	keyUsingHardware                  uintptr
	keyRealTime                       uintptr
	keyAllowFrameReordering           uintptr
	keyProfileLevel                   uintptr
	valueH264BaselineAutoLevel        uintptr
	keyAverageBitRate                 uintptr
	keyExpectedFrameRate              uintptr
	keyMaxKeyFrameInterval            uintptr
	keySupportsBaseFrameQP            uintptr
	keyForceKeyFrame                  uintptr
	keyBaseFrameQP                    uintptr
	keyPixelBufferPixelFormat         uintptr
	keyPixelBufferWidth               uintptr
	keyPixelBufferHeight              uintptr
	keyPixelBufferIOSurfaceProperties uintptr
	outputCallback                    uintptr

	nextEncoderID atomic.Uintptr
	encoders      sync.Map
)

func Loaded() bool { return load() == nil }

func load() error {
	loadOnce.Do(func() {
		loadErr = loadFrameworks()
	})
	return loadErr
}

func loadFrameworks() error {
	coreFoundation, err := openFramework("CoreFoundation")
	if err != nil {
		return err
	}
	coreMedia, err := openFramework("CoreMedia")
	if err != nil {
		return err
	}
	coreVideo, err := openFramework("CoreVideo")
	if err != nil {
		return err
	}
	videoToolbox, err := openFramework("VideoToolbox")
	if err != nil {
		return err
	}

	bindings := []struct {
		handle uintptr
		name   string
		target any
	}{
		{coreFoundation, "CFDictionaryCreate", &cfDictionaryCreate},
		{coreFoundation, "CFNumberCreate", &cfNumberCreate},
		{coreFoundation, "CFBooleanGetValue", &cfBooleanGetValue},
		{coreFoundation, "CFRelease", &cfRelease},
		{videoToolbox, "VTCompressionSessionCreate", &vtCompressionSessionCreate},
		{videoToolbox, "VTCompressionSessionInvalidate", &vtCompressionSessionInvalidate},
		{videoToolbox, "VTCompressionSessionGetPixelBufferPool", &vtCompressionSessionGetPixelBufferPool},
		{videoToolbox, "VTCompressionSessionPrepareToEncodeFrames", &vtCompressionSessionPrepareToEncodeFrames},
		{videoToolbox, "VTCompressionSessionEncodeFrame", &vtCompressionSessionEncodeFrame},
		{videoToolbox, "VTCompressionSessionCompleteFrames", &vtCompressionSessionCompleteFrames},
		{videoToolbox, "VTSessionSetProperty", &vtSessionSetProperty},
		{videoToolbox, "VTSessionCopyProperty", &vtSessionCopyProperty},
		{coreVideo, "CVPixelBufferPoolCreatePixelBuffer", &cvPixelBufferPoolCreatePixelBuffer},
		{coreVideo, "CVPixelBufferLockBaseAddress", &cvPixelBufferLockBaseAddress},
		{coreVideo, "CVPixelBufferUnlockBaseAddress", &cvPixelBufferUnlockBaseAddress},
		{coreVideo, "CVPixelBufferGetPlaneCount", &cvPixelBufferGetPlaneCount},
		{coreVideo, "CVPixelBufferGetBaseAddressOfPlane", &cvPixelBufferGetBaseAddressOfPlane},
		{coreVideo, "CVPixelBufferGetWidthOfPlane", &cvPixelBufferGetWidthOfPlane},
		{coreVideo, "CVPixelBufferGetHeightOfPlane", &cvPixelBufferGetHeightOfPlane},
		{coreVideo, "CVPixelBufferGetBytesPerRowOfPlane", &cvPixelBufferGetBytesPerRowOfPlane},
		{coreMedia, "CMSampleBufferDataIsReady", &cmSampleBufferDataIsReady},
		{coreMedia, "CMSampleBufferGetDataBuffer", &cmSampleBufferGetDataBuffer},
		{coreMedia, "CMSampleBufferGetFormatDescription", &cmSampleBufferGetFormatDescription},
		{coreMedia, "CMBlockBufferGetDataLength", &cmBlockBufferGetDataLength},
		{coreMedia, "CMBlockBufferGetDataPointer", &cmBlockBufferGetDataPointer},
		{coreMedia, "CMBlockBufferCopyDataBytes", &cmBlockBufferCopyDataBytes},
		{coreMedia, "CMVideoFormatDescriptionGetH264ParameterSetAtIndex", &cmVideoFormatDescriptionGetH264ParameterSetAtIndex},
	}
	for _, binding := range bindings {
		if err := bind(binding.handle, binding.name, binding.target); err != nil {
			return err
		}
	}

	if cfTrue, err = referenceSymbol(coreFoundation, "kCFBooleanTrue"); err != nil {
		return err
	}
	if cfFalse, err = referenceSymbol(coreFoundation, "kCFBooleanFalse"); err != nil {
		return err
	}
	if cfTypeDictionaryKeyCallbacks, err = addressSymbol(coreFoundation, "kCFTypeDictionaryKeyCallBacks"); err != nil {
		return err
	}
	if cfTypeDictionaryValueCallbacks, err = addressSymbol(coreFoundation, "kCFTypeDictionaryValueCallBacks"); err != nil {
		return err
	}
	refs := []struct {
		handle uintptr
		name   string
		out    *uintptr
	}{
		{videoToolbox, "kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder", &keyRequireHardware},
		{videoToolbox, "kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder", &keyUsingHardware},
		{videoToolbox, "kVTCompressionPropertyKey_RealTime", &keyRealTime},
		{videoToolbox, "kVTCompressionPropertyKey_AllowFrameReordering", &keyAllowFrameReordering},
		{videoToolbox, "kVTCompressionPropertyKey_ProfileLevel", &keyProfileLevel},
		{videoToolbox, "kVTProfileLevel_H264_Baseline_AutoLevel", &valueH264BaselineAutoLevel},
		{videoToolbox, "kVTCompressionPropertyKey_AverageBitRate", &keyAverageBitRate},
		{videoToolbox, "kVTCompressionPropertyKey_ExpectedFrameRate", &keyExpectedFrameRate},
		{videoToolbox, "kVTCompressionPropertyKey_MaxKeyFrameInterval", &keyMaxKeyFrameInterval},
		{videoToolbox, "kVTEncodeFrameOptionKey_ForceKeyFrame", &keyForceKeyFrame},
		{coreVideo, "kCVPixelBufferPixelFormatTypeKey", &keyPixelBufferPixelFormat},
		{coreVideo, "kCVPixelBufferWidthKey", &keyPixelBufferWidth},
		{coreVideo, "kCVPixelBufferHeightKey", &keyPixelBufferHeight},
		{coreVideo, "kCVPixelBufferIOSurfacePropertiesKey", &keyPixelBufferIOSurfaceProperties},
	}
	for _, ref := range refs {
		value, err := referenceSymbol(ref.handle, ref.name)
		if err != nil {
			return err
		}
		*ref.out = value
	}
	keySupportsBaseFrameQP, _ = optionalReferenceSymbol(videoToolbox, "kVTCompressionPropertyKey_SupportsBaseFrameQP")
	keyBaseFrameQP, _ = optionalReferenceSymbol(videoToolbox, "kVTEncodeFrameOptionKey_BaseFrameQP")
	outputCallback = purego.NewCallback(videoToolboxOutputCallback)
	return nil
}

func openFramework(name string) (uintptr, error) {
	path := "/System/Library/Frameworks/" + name + ".framework/" + name
	handle, err := purego.Dlopen(path, purego.RTLD_NOW|purego.RTLD_GLOBAL)
	if err != nil {
		return 0, fmt.Errorf("videotoolbox: open %s: %w", name, err)
	}
	return handle, nil
}

func bind(handle uintptr, name string, target any) error {
	address, err := purego.Dlsym(handle, name)
	if err != nil {
		return fmt.Errorf("videotoolbox: resolve %s: %w", name, err)
	}
	purego.RegisterFunc(target, address)
	return nil
}

func addressSymbol(handle uintptr, name string) (uintptr, error) {
	address, err := purego.Dlsym(handle, name)
	if err != nil {
		return 0, fmt.Errorf("videotoolbox: resolve %s: %w", name, err)
	}
	return address, nil
}

func referenceSymbol(handle uintptr, name string) (uintptr, error) {
	address, err := addressSymbol(handle, name)
	if err != nil {
		return 0, err
	}
	value := *(*uintptr)(unsafe.Pointer(address))
	if value == 0 {
		return 0, fmt.Errorf("videotoolbox: %s is nil", name)
	}
	return value, nil
}

func optionalReferenceSymbol(handle uintptr, name string) (uintptr, error) {
	address, err := purego.Dlsym(handle, name)
	if err != nil {
		return 0, err
	}
	return *(*uintptr)(unsafe.Pointer(address)), nil
}

func Open(cfg Config) (*Encoder, error) {
	if cfg.Width <= 0 || cfg.Height <= 0 || cfg.Width&1 != 0 || cfg.Height&1 != 0 {
		return nil, errors.New("videotoolbox: dimensions must be positive and even")
	}
	if err := load(); err != nil {
		return nil, err
	}
	if cfg.FPSNum <= 0 || cfg.FPSDen <= 0 {
		cfg.FPSNum, cfg.FPSDen = 30, 1
	}
	if cfg.QP <= 0 {
		cfg.QP = 26
	} else if cfg.QP > 51 {
		cfg.QP = 51
	}

	e := &Encoder{
		id:      nextEncoderID.Add(1),
		results: make(chan callbackResult, 1),
		width:   cfg.Width,
		height:  cfg.Height,
		fpsNum:  cfg.FPSNum,
		fpsDen:  cfg.FPSDen,
	}
	encoders.Store(e.id, e)
	ok := false
	defer func() {
		if !ok {
			encoders.Delete(e.id)
			e.release()
		}
	}()

	requireHardware := createDictionary([]uintptr{keyRequireHardware}, []uintptr{cfTrue})
	if requireHardware == 0 {
		return nil, errors.New("videotoolbox: create hardware requirement dictionary")
	}
	defer cfRelease(requireHardware)

	pixelAttributes, err := createPixelBufferAttributes(cfg.Width, cfg.Height)
	if err != nil {
		return nil, err
	}
	defer cfRelease(pixelAttributes)

	status := vtCompressionSessionCreate(0, int32(cfg.Width), int32(cfg.Height), codecH264, requireHardware, pixelAttributes, 0, outputCallback, e.id, &e.session)
	if status != 0 || e.session == 0 {
		return nil, statusError("create compression session", status)
	}
	if err := e.configure(cfg); err != nil {
		return nil, err
	}
	if status := vtCompressionSessionPrepareToEncodeFrames(e.session); status != 0 {
		return nil, statusError("prepare encoder", status)
	}
	if err := e.verifyHardware(); err != nil {
		return nil, err
	}
	if vtCompressionSessionGetPixelBufferPool(e.session) == 0 {
		return nil, errors.New("videotoolbox: encoder did not provide a pixel buffer pool")
	}
	if e.forceKey == 0 {
		e.forceKey = createDictionary([]uintptr{keyForceKeyFrame}, []uintptr{cfTrue})
		if e.forceKey == 0 {
			return nil, errors.New("videotoolbox: create force-keyframe dictionary")
		}
	}
	ok = true
	return e, nil
}

func createPixelBufferAttributes(width, height int) (uintptr, error) {
	format := int32(pixelFormatNV12)
	w, h := int32(width), int32(height)
	formatRef := cfNumberCreate(0, cfNumberSInt32Type, unsafe.Pointer(&format))
	widthRef := cfNumberCreate(0, cfNumberSInt32Type, unsafe.Pointer(&w))
	heightRef := cfNumberCreate(0, cfNumberSInt32Type, unsafe.Pointer(&h))
	if formatRef == 0 || widthRef == 0 || heightRef == 0 {
		if formatRef != 0 {
			cfRelease(formatRef)
		}
		if widthRef != 0 {
			cfRelease(widthRef)
		}
		if heightRef != 0 {
			cfRelease(heightRef)
		}
		return 0, errors.New("videotoolbox: create pixel buffer numbers")
	}
	defer cfRelease(formatRef)
	defer cfRelease(widthRef)
	defer cfRelease(heightRef)

	ioSurface := createDictionary(nil, nil)
	if ioSurface == 0 {
		return 0, errors.New("videotoolbox: create IOSurface attributes")
	}
	defer cfRelease(ioSurface)
	attributes := createDictionary(
		[]uintptr{keyPixelBufferPixelFormat, keyPixelBufferWidth, keyPixelBufferHeight, keyPixelBufferIOSurfaceProperties},
		[]uintptr{formatRef, widthRef, heightRef, ioSurface},
	)
	if attributes == 0 {
		return 0, errors.New("videotoolbox: create pixel buffer attributes")
	}
	return attributes, nil
}

func createDictionary(keys, values []uintptr) uintptr {
	if len(keys) != len(values) {
		return 0
	}
	if len(keys) == 0 {
		return cfDictionaryCreate(0, nil, nil, 0, cfTypeDictionaryKeyCallbacks, cfTypeDictionaryValueCallbacks)
	}
	return cfDictionaryCreate(0, &keys[0], &values[0], int64(len(keys)), cfTypeDictionaryKeyCallbacks, cfTypeDictionaryValueCallbacks)
}

func (e *Encoder) configure(cfg Config) error {
	if err := setProperty(e.session, keyRealTime, cfTrue); err != nil {
		return err
	}
	if err := setProperty(e.session, keyAllowFrameReordering, cfFalse); err != nil {
		return err
	}
	if err := setProperty(e.session, keyProfileLevel, valueH264BaselineAutoLevel); err != nil {
		return err
	}
	if cfg.BitrateBitsPerSecond > 0 {
		if err := setInt32Property(e.session, keyAverageBitRate, int32(cfg.BitrateBitsPerSecond)); err != nil {
			return err
		}
	} else if !e.configureConstantQP(cfg.QP) {
		if err := setInt32Property(e.session, keyAverageBitRate, int32(fallbackBitrate(cfg))); err != nil {
			return err
		}
	}
	expectedFPS := int32((int64(cfg.FPSNum) + int64(cfg.FPSDen)/2) / int64(cfg.FPSDen))
	if expectedFPS < 1 {
		expectedFPS = 1
	}
	if err := setInt32Property(e.session, keyExpectedFrameRate, expectedFPS); err != nil {
		return err
	}
	if cfg.GOPSize > 0 {
		if err := setInt32Property(e.session, keyMaxKeyFrameInterval, int32(cfg.GOPSize)); err != nil {
			return err
		}
	}
	return nil
}

func (e *Encoder) configureConstantQP(qp int) bool {
	if keySupportsBaseFrameQP == 0 || keyBaseFrameQP == 0 {
		return false
	}
	var supported uintptr
	if status := vtSessionCopyProperty(e.session, keySupportsBaseFrameQP, 0, &supported); status != 0 || supported == 0 {
		return false
	}
	defer cfRelease(supported)
	if !cfBooleanGetValue(supported) {
		return false
	}
	value := int32(qp)
	valueRef := cfNumberCreate(0, cfNumberSInt32Type, unsafe.Pointer(&value))
	if valueRef == 0 {
		return false
	}
	defer cfRelease(valueRef)
	e.frameOptions = createDictionary([]uintptr{keyBaseFrameQP}, []uintptr{valueRef})
	if e.frameOptions == 0 {
		return false
	}
	e.forceKey = createDictionary([]uintptr{keyBaseFrameQP, keyForceKeyFrame}, []uintptr{valueRef, cfTrue})
	if e.forceKey == 0 {
		cfRelease(e.frameOptions)
		e.frameOptions = 0
		return false
	}
	return true
}

func fallbackBitrate(cfg Config) int {
	bitrate := cfg.Width * cfg.Height * cfg.FPSNum / cfg.FPSDen / 10
	bitrate = bitrate * (52 - cfg.QP) / 26
	if bitrate < 100000 {
		return 100000
	}
	return bitrate
}

func setInt32Property(session, key uintptr, value int32) error {
	ref := cfNumberCreate(0, cfNumberSInt32Type, unsafe.Pointer(&value))
	if ref == 0 {
		return errors.New("videotoolbox: create numeric property")
	}
	defer cfRelease(ref)
	return setProperty(session, key, ref)
}

func setProperty(session, key, value uintptr) error {
	if value == 0 {
		return errors.New("videotoolbox: property value is unavailable")
	}
	if status := vtSessionSetProperty(session, key, value); status != 0 {
		return statusError("set encoder property", status)
	}
	return nil
}

func (e *Encoder) verifyHardware() error {
	var value uintptr
	if status := vtSessionCopyProperty(e.session, keyUsingHardware, 0, &value); status != 0 {
		return statusError("query hardware encoder", status)
	}
	if value == 0 {
		return errors.New("videotoolbox: hardware encoder state is unavailable")
	}
	defer cfRelease(value)
	if !cfBooleanGetValue(value) {
		return errors.New("videotoolbox: VideoToolbox selected a software encoder")
	}
	return nil
}

func (e *Encoder) Encode(i420 []byte) ([]byte, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed {
		return nil, errors.New("videotoolbox: encode on a closed encoder")
	}
	if e.drained {
		return nil, errors.New("videotoolbox: encode after drain")
	}
	if len(i420) != e.width*e.height*3/2 {
		return nil, errors.New("videotoolbox: invalid I420 frame size")
	}
	pool := vtCompressionSessionGetPixelBufferPool(e.session)
	if pool == 0 {
		return nil, errors.New("videotoolbox: pixel buffer pool is unavailable")
	}
	var pixelBuffer uintptr
	if status := cvPixelBufferPoolCreatePixelBuffer(0, pool, &pixelBuffer); status != 0 || pixelBuffer == 0 {
		return nil, statusError("allocate pixel buffer", status)
	}
	if err := e.writeI420(pixelBuffer, i420); err != nil {
		cfRelease(pixelBuffer)
		return nil, err
	}

	e.sequence++
	sequence := e.sequence
	frameProperties := e.frameOptions
	if e.force {
		frameProperties = e.forceKey
		e.force = false
	}
	pts := cmTime{Value: int64(sequence-1) * int64(e.fpsDen), Timescale: int32(e.fpsNum), Flags: 1}
	duration := cmTime{Value: int64(e.fpsDen), Timescale: int32(e.fpsNum), Flags: 1}
	var infoFlags uint32
	status := vtCompressionSessionEncodeFrame(e.session, pixelBuffer, pts, duration, frameProperties, sequence, &infoFlags)
	cfRelease(pixelBuffer)
	if status != 0 {
		return nil, statusError("encode frame", status)
	}
	result := <-e.results
	if result.sequence != sequence {
		return nil, fmt.Errorf("videotoolbox: callback sequence %d, want %d", result.sequence, sequence)
	}
	if result.err != nil {
		return nil, result.err
	}
	if infoFlags&encodeInfoFrameDropped != 0 || len(result.packet) == 0 {
		return nil, errors.New("videotoolbox: encoder dropped the frame")
	}
	return result.packet, nil
}

func (e *Encoder) writeI420(pixelBuffer uintptr, i420 []byte) error {
	if status := cvPixelBufferLockBaseAddress(pixelBuffer, 0); status != 0 {
		return statusError("lock pixel buffer", status)
	}
	defer cvPixelBufferUnlockBaseAddress(pixelBuffer, 0)
	if cvPixelBufferGetPlaneCount(pixelBuffer) != 2 {
		return errors.New("videotoolbox: expected a two-plane NV12 pixel buffer")
	}

	yBase := cvPixelBufferGetBaseAddressOfPlane(pixelBuffer, 0)
	uvBase := cvPixelBufferGetBaseAddressOfPlane(pixelBuffer, 1)
	yStride := int(cvPixelBufferGetBytesPerRowOfPlane(pixelBuffer, 0))
	uvStride := int(cvPixelBufferGetBytesPerRowOfPlane(pixelBuffer, 1))
	yWidth := int(cvPixelBufferGetWidthOfPlane(pixelBuffer, 0))
	yHeight := int(cvPixelBufferGetHeightOfPlane(pixelBuffer, 0))
	uvHeight := int(cvPixelBufferGetHeightOfPlane(pixelBuffer, 1))
	if yBase == 0 || uvBase == 0 || yWidth < e.width || yHeight < e.height || uvHeight < e.height/2 || yStride < e.width || uvStride < e.width {
		return errors.New("videotoolbox: incompatible NV12 pixel buffer layout")
	}

	yPlane := unsafe.Slice((*byte)(unsafe.Pointer(yBase)), yStride*yHeight)
	uvPlane := unsafe.Slice((*byte)(unsafe.Pointer(uvBase)), uvStride*uvHeight)
	for row := 0; row < e.height; row++ {
		copy(yPlane[row*yStride:row*yStride+e.width], i420[row*e.width:(row+1)*e.width])
	}
	ySize := e.width * e.height
	chromaWidth, chromaHeight := e.width/2, e.height/2
	u := i420[ySize : ySize+chromaWidth*chromaHeight]
	v := i420[ySize+chromaWidth*chromaHeight:]
	for row := 0; row < chromaHeight; row++ {
		dst := uvPlane[row*uvStride : row*uvStride+e.width]
		srcOffset := row * chromaWidth
		for col := 0; col < chromaWidth; col++ {
			dst[col*2] = u[srcOffset+col]
			dst[col*2+1] = v[srcOffset+col]
		}
	}
	return nil
}

func (e *Encoder) ForceKeyFrame() {
	e.mu.Lock()
	if !e.closed {
		e.force = true
	}
	e.mu.Unlock()
}

func (e *Encoder) Drain() ([]byte, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed || e.drained {
		return nil, nil
	}
	e.drained = true
	if status := vtCompressionSessionCompleteFrames(e.session, cmTime{}); status != 0 {
		return nil, statusError("complete frames", status)
	}
	return nil, nil
}

func (e *Encoder) Close() error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.closed {
		return nil
	}
	e.closed = true
	if !e.drained && e.session != 0 {
		vtCompressionSessionCompleteFrames(e.session, cmTime{})
	}
	encoders.Delete(e.id)
	e.release()
	return nil
}

func (e *Encoder) release() {
	if e.session != 0 {
		vtCompressionSessionInvalidate(e.session)
		cfRelease(e.session)
		e.session = 0
	}
	if e.frameOptions != 0 {
		cfRelease(e.frameOptions)
		e.frameOptions = 0
	}
	if e.forceKey != 0 {
		cfRelease(e.forceKey)
		e.forceKey = 0
	}
}

func videoToolboxOutputCallback(refCon, sourceFrameRefCon uintptr, status int32, infoFlags uint32, sampleBuffer uintptr) {
	value, ok := encoders.Load(refCon)
	if !ok {
		return
	}
	e := value.(*Encoder)
	result := callbackResult{sequence: sourceFrameRefCon}
	if status != 0 {
		result.err = statusError("compression callback", status)
	} else if infoFlags&encodeInfoFrameDropped != 0 || sampleBuffer == 0 {
		result.err = errors.New("videotoolbox: encoder dropped the frame")
	} else {
		result.packet, result.err = sampleBufferAnnexB(sampleBuffer)
	}
	e.results <- result
}

func sampleBufferAnnexB(sampleBuffer uintptr) ([]byte, error) {
	if !cmSampleBufferDataIsReady(sampleBuffer) {
		return nil, errors.New("videotoolbox: compressed sample is not ready")
	}
	block := cmSampleBufferGetDataBuffer(sampleBuffer)
	format := cmSampleBufferGetFormatDescription(sampleBuffer)
	if block == 0 || format == 0 {
		return nil, errors.New("videotoolbox: compressed sample is incomplete")
	}
	data, err := blockBufferBytes(block)
	if err != nil {
		return nil, err
	}
	var nalLength int32
	sps, err := h264ParameterSet(format, 0, &nalLength)
	if err != nil {
		return nil, err
	}
	pps, err := h264ParameterSet(format, 1, nil)
	if err != nil {
		return nil, err
	}
	return avccToAnnexB(data, int(nalLength), sps, pps)
}

func blockBufferBytes(block uintptr) ([]byte, error) {
	total := cmBlockBufferGetDataLength(block)
	if total == 0 {
		return nil, errors.New("videotoolbox: compressed block is empty")
	}
	var contiguous, reported, pointer uintptr
	if status := cmBlockBufferGetDataPointer(block, 0, &contiguous, &reported, &pointer); status == 0 && pointer != 0 && reported == total && contiguous >= total {
		return unsafe.Slice((*byte)(unsafe.Pointer(pointer)), int(total)), nil
	}
	out := make([]byte, int(total))
	if status := cmBlockBufferCopyDataBytes(block, 0, total, unsafe.Pointer(&out[0])); status != 0 {
		return nil, statusError("copy compressed block", status)
	}
	return out, nil
}

func h264ParameterSet(format uintptr, index uintptr, nalLength *int32) ([]byte, error) {
	var pointer, size, count uintptr
	if status := cmVideoFormatDescriptionGetH264ParameterSetAtIndex(format, index, &pointer, &size, &count, nalLength); status != 0 {
		return nil, statusError("read H.264 parameter set", status)
	}
	if pointer == 0 || size == 0 || count < 2 {
		return nil, errors.New("videotoolbox: H.264 parameter sets are unavailable")
	}
	return unsafe.Slice((*byte)(unsafe.Pointer(pointer)), int(size)), nil
}

func statusError(operation string, status int32) error {
	return fmt.Errorf("videotoolbox: %s failed with OSStatus %d", operation, status)
}
