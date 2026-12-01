//go:build linux && (amd64 || arm64)

package vaapi

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"unsafe"
)

type display struct {
	node   *os.File
	handle uintptr
	major  int32
	minor  int32
	vendor string
}

func renderNodeCandidates() []string {
	nodes := make([]string, 0, 16)
	for i := 128; i < 144; i++ {
		nodes = append(nodes, fmt.Sprintf("/dev/dri/renderD%d", i))
	}
	return nodes
}

func openEncodeDisplay() (*display, profileChoice, Entrypoint, error) {
	if err := loadLibrary(); err != nil {
		return nil, profileChoice{}, 0, err
	}
	var lastErr error
	for _, path := range renderNodeCandidates() {
		d, err := openDisplayAt(path)
		if errors.Is(err, fs.ErrNotExist) {
			continue
		}
		if err != nil {
			lastErr = err
			continue
		}
		choice, entry, err := d.findEncodeProfile()
		if err != nil {
			lastErr = fmt.Errorf("vaapi: %s (%s): %w", path, d.vendor, err)
			d.close()
			continue
		}
		return d, choice, entry, nil
	}
	if lastErr == nil {
		lastErr = errors.New("vaapi: no DRM render node was found")
	}
	return nil, profileChoice{}, 0, lastErr
}

func openDisplayAt(path string) (*display, error) {
	f, err := os.OpenFile(path, os.O_RDWR, 0)
	if err != nil {
		return nil, err
	}
	fd := int32(f.Fd())
	handle := getDisplayDRM(fd)
	if handle == 0 {
		f.Close()
		return nil, fmt.Errorf("vaapi: vaGetDisplayDRM refused %s", path)
	}
	var major, minor int32
	if err := check("vaInitialize", vaInitialize(handle, &major, &minor)); err != nil {
		f.Close()
		return nil, fmt.Errorf("vaapi: %s: %w", path, err)
	}
	d := &display{node: f, handle: handle, major: major, minor: minor}
	if vaQueryVendorString != nil {
		d.vendor = vaQueryVendorString(handle)
	}
	return d, nil
}

func (d *display) close() {
	if d == nil {
		return
	}
	if d.handle != 0 {
		vaTerminate(d.handle)
		d.handle = 0
	}
	if d.node != nil {
		d.node.Close()
		d.node = nil
	}
}

type profileChoice struct {
	profile  Profile
	baseline bool
}

type encodeCandidate struct {
	choice     profileChoice
	entrypoint Entrypoint
}

var candidateProfiles = []profileChoice{
	{ProfileH264Main, false},
	{ProfileH264High, false},
	{ProfileH264ConstrainedBaseline, true},
}

var encodeEntrypoints = []Entrypoint{EntrypointEncSlice, EntrypointEncSliceLP}

func (d *display) findEncodeCandidates() ([]encodeCandidate, error) {
	max := vaMaxNumEntrypoints(d.handle)
	if max <= 0 {
		max = 32
	}
	entrypoints := make([]int32, max)
	var out []encodeCandidate
	for _, want := range encodeEntrypoints {
		for _, cand := range candidateProfiles {
			n := int32(len(entrypoints))
			st := vaQueryConfigEntrypoints(d.handle, int32(cand.profile), unsafe.Pointer(&entrypoints[0]), &n)
			if Status(st) != StatusSuccess {
				continue
			}
			if n < 0 || int(n) > len(entrypoints) {
				n = int32(len(entrypoints))
			}
			for _, e := range entrypoints[:n] {
				if Entrypoint(e) == want {
					out = append(out, encodeCandidate{choice: cand, entrypoint: want})
					break
				}
			}
		}
	}
	if len(out) == 0 {
		return nil, errors.New("no H.264 encode entry point was found")
	}
	return out, nil
}

func (d *display) findEncodeProfile() (profileChoice, Entrypoint, error) {
	candidates, err := d.findEncodeCandidates()
	if err != nil {
		return profileChoice{}, 0, err
	}
	return candidates[0].choice, candidates[0].entrypoint, nil
}

func selectRateControl(supported uint32) uint32 {
	if supported == 0 || supported == AttribNotSupported {
		return RCCQP
	}
	for _, mode := range []uint32{RCCQP, RCVBR, RCCBR, RCNone} {
		if supported&mode != 0 {
			return mode
		}
	}
	return RCCQP
}

func (d *display) createConfig(profile Profile, entry Entrypoint) (cfg uint32, packedHeaders uint32, rateControl uint32, err error) {
	rateControl = RCCQP
	if vaGetConfigAttributes != nil {
		query := [2]ConfigAttrib{
			{Type: ConfigAttribRateControl},
			{Type: ConfigAttribEncPackedHeaders},
		}
		if Status(vaGetConfigAttributes(d.handle, int32(profile), int32(entry), unsafe.Pointer(&query[0]), int32(len(query)))) == StatusSuccess {
			rateControl = selectRateControl(query[0].Value)
			if query[1].Value != AttribNotSupported {
				packedHeaders = query[1].Value & (PackedHeaderSequence | PackedHeaderPicture | PackedHeaderSlice)
			}
		}
	}

	attribs := make([]ConfigAttrib, 0, 3)
	attribs = append(attribs,
		ConfigAttrib{Type: ConfigAttribRTFormat, Value: RTFormatYUV420},
		ConfigAttrib{Type: ConfigAttribRateControl, Value: rateControl},
	)
	if packedHeaders != 0 {
		attribs = append(attribs, ConfigAttrib{Type: ConfigAttribEncPackedHeaders, Value: packedHeaders})
	}
	err = check("vaCreateConfig", vaCreateConfig(d.handle, int32(profile), int32(entry),
		unsafe.Pointer(&attribs[0]), int32(len(attribs)), &cfg))
	if err != nil {
		return 0, 0, 0, err
	}
	return cfg, packedHeaders, rateControl, nil
}
