package mf

import "unsafe"

var (
	CodecAPIAVEncCommonRateControlMode     = GUID{Data1: 0x1c0608e9, Data2: 0x370c, Data3: 0x4710, Data4: [8]byte{0x8a, 0x58, 0xcb, 0x61, 0x81, 0xc4, 0x24, 0x23}}
	CodecAPIAVEncCommonLowLatency          = GUID{Data1: 0x9d3ecd55, Data2: 0x89e8, Data3: 0x490a, Data4: [8]byte{0x97, 0x0a, 0x0c, 0x95, 0x48, 0xd5, 0xa5, 0x6e}}
	CodecAPIAVEncMPVGOPSize                = GUID{Data1: 0x95f31b26, Data2: 0x95a4, Data3: 0x41aa, Data4: [8]byte{0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1}}
	CodecAPIAVEncMPVDefaultBPictureCount   = GUID{Data1: 0x8d390aac, Data2: 0xdc5c, Data3: 0x4200, Data4: [8]byte{0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2}}
	CodecAPIAVEncVideoForceKeyFrame        = GUID{Data1: 0x398c1b98, Data2: 0x8353, Data3: 0x475a, Data4: [8]byte{0x9e, 0xf2, 0x8f, 0x26, 0x5d, 0x26, 0x03, 0x45}}
	CodecAPIAVEncVideoEncodeQP             = GUID{Data1: 0x2cb5696b, Data2: 0x23fb, Data3: 0x4ce1, Data4: [8]byte{0xa0, 0xf9, 0xef, 0x5b, 0x90, 0xfd, 0x55, 0xca}}
	CodecAPIAVEncVideoEncodeFrameTypeQP    = GUID{Data1: 0xaa70b610, Data2: 0xe03f, Data3: 0x450c, Data4: [8]byte{0xad, 0x07, 0x07, 0x31, 0x4e, 0x63, 0x9c, 0xe7}}
	CodecAPIAVEncVideoMinQP                = GUID{Data1: 0x0ee22c6a, Data2: 0xa37c, Data3: 0x4568, Data4: [8]byte{0xb5, 0xf1, 0x9d, 0x4c, 0x2b, 0x3a, 0xb8, 0x86}}
	CodecAPIAVEncVideoMaxQP                = GUID{Data1: 0x3daf6f66, Data2: 0xa6a7, Data3: 0x45e0, Data4: [8]byte{0xa8, 0xe5, 0xf2, 0x74, 0x3f, 0x46, 0xa3, 0xa2}}
)

const AVEncCommonRateControlModeQuality = 3

const (
	codecAPISetValue = 9

	vtBool      = 11
	vtUI4       = 19
	vtUI8       = 21
	variantTrue = 0xFFFF
)

type variant struct {
	vt        uint16
	reserved1 uint16
	reserved2 uint16
	reserved3 uint16
	value     uint64
	record    uint64
}

type codecAPI struct {
	obj unknown
}

func (t *Transform) codecAPI() (*codecAPI, error) {
	u, err := t.obj.queryInterface(&IIDICodecAPI)
	if err != nil {
		return nil, err
	}
	return &codecAPI{obj: u}, nil
}

func (c *codecAPI) Release() {
	c.obj.release()
	c.obj = unknown{}
}

func (c *codecAPI) set(api *GUID, vt uint16, v uint64) error {
	val := variant{vt: vt, value: v}
	return check("ICodecAPI::SetValue", hr(c.obj.p, codecAPISetValue,
		uintptr(unsafe.Pointer(api)), uintptr(unsafe.Pointer(&val))))
}

func (c *codecAPI) setUint32(api *GUID, v uint32) error {
	if err := c.set(api, vtUI4, uint64(v)); err == nil {
		return nil
	}
	return c.set(api, vtUI8, uint64(v))
}

func (c *codecAPI) setBool(api *GUID, v bool) error {
	var raw uint64
	if v {
		raw = variantTrue
	}
	return c.set(api, vtBool, raw)
}

func (t *Transform) configureStreamingOptions(lowLatency bool, gopSize int) {
	if lowLatency {
		if attrs, err := t.Attributes(); err == nil {
			_ = setAttributeUint32(attrs, &MFLowLatency, 1)
			attrs.release()
		}
	}
	api, err := t.codecAPI()
	if err != nil {
		return
	}
	defer api.Release()
	if lowLatency {
		_ = api.setBool(&CodecAPIAVEncCommonLowLatency, true)
		_ = api.setUint32(&CodecAPIAVEncMPVDefaultBPictureCount, 0)
	}
	if gopSize > 0 {
		_ = api.setUint32(&CodecAPIAVEncMPVGOPSize, uint32(gopSize))
	}
}

func (t *Transform) forceKeyFrame() error {
	api, err := t.codecAPI()
	if err != nil {
		return err
	}
	defer api.Release()
	return api.setUint32(&CodecAPIAVEncVideoForceKeyFrame, 1)
}

func (t *Transform) setConstantQuantiser(qp int) error {
	api, err := t.codecAPI()
	if err != nil {
		return err
	}
	defer api.Release()
	if err := api.setUint32(&CodecAPIAVEncCommonRateControlMode, AVEncCommonRateControlModeQuality); err != nil {
		return err
	}
	if err := api.setUint32(&CodecAPIAVEncVideoEncodeQP, uint32(qp)); err != nil {
		return err
	}
	q := uint64(qp)
	if api.set(&CodecAPIAVEncVideoEncodeFrameTypeQP, vtUI8, q|q<<16|q<<32) == nil {
		return nil
	}
	if err := api.setUint32(&CodecAPIAVEncVideoMinQP, uint32(qp)); err != nil {
		return err
	}
	return api.setUint32(&CodecAPIAVEncVideoMaxQP, uint32(qp))
}
