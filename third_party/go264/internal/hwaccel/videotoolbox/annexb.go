package videotoolbox

import "fmt"

func avccToAnnexB(data []byte, lengthSize int, parameterSets ...[]byte) ([]byte, error) {
	if lengthSize < 1 || lengthSize > 4 {
		return nil, fmt.Errorf("videotoolbox: unsupported NAL length size %d", lengthSize)
	}

	total := 0
	idr := false
	for offset := 0; offset < len(data); {
		if len(data)-offset < lengthSize {
			return nil, fmt.Errorf("videotoolbox: truncated NAL length at byte %d", offset)
		}
		n := 0
		for _, b := range data[offset : offset+lengthSize] {
			n = n<<8 | int(b)
		}
		offset += lengthSize
		if n <= 0 || n > len(data)-offset {
			return nil, fmt.Errorf("videotoolbox: invalid NAL length %d at byte %d", n, offset-lengthSize)
		}
		if data[offset]&0x1f == 5 {
			idr = true
		}
		total += 4 + n
		offset += n
	}
	if idr {
		for _, parameterSet := range parameterSets {
			if len(parameterSet) > 0 {
				total += 4 + len(parameterSet)
			}
		}
	}

	out := make([]byte, 0, total)
	if idr {
		for _, parameterSet := range parameterSets {
			if len(parameterSet) == 0 {
				continue
			}
			out = append(out, 0, 0, 0, 1)
			out = append(out, parameterSet...)
		}
	}
	for offset := 0; offset < len(data); {
		n := 0
		for _, b := range data[offset : offset+lengthSize] {
			n = n<<8 | int(b)
		}
		offset += lengthSize
		out = append(out, 0, 0, 0, 1)
		out = append(out, data[offset:offset+n]...)
		offset += n
	}
	return out, nil
}
