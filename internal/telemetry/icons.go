package telemetry

import (
	"bytes"
	"encoding/base64"
	"encoding/binary"
	"image"
	"image/color"
	"image/png"
	"os"
	"strings"
	"sync"
)

const (
	maxIconRawBytes  = 24 * 1024
	maxIconCacheSize = 256
	targetIconPx     = 32
)

var (
	processIconCacheMu sync.RWMutex
	processIconCache   = make(map[string]string)
)

func cachedProcessIcon(key string, resolve func() string) string {
	if key == "" {
		return ""
	}
	processIconCacheMu.RLock()
	if v, ok := processIconCache[key]; ok {
		processIconCacheMu.RUnlock()
		return v
	}
	processIconCacheMu.RUnlock()

	val := resolve()

	processIconCacheMu.Lock()
	if len(processIconCache) >= maxIconCacheSize {
		// Simple bounded reset when full to prevent unbounded growth.
		processIconCache = make(map[string]string, maxIconCacheSize/2)
	}
	processIconCache[key] = val
	processIconCacheMu.Unlock()
	return val
}

// encodePNGIconBytes takes raw PNG bytes, downscales if larger than 48x48,
// and returns a compact data:image/png;base64,... URI (or "" if invalid/too large).
func encodePNGIconBytes(raw []byte) string {
	if len(raw) < 16 || !bytes.HasPrefix(raw, []byte{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'}) {
		return ""
	}
	img, err := png.Decode(bytes.NewReader(raw))
	if err != nil {
		if len(raw) <= maxIconRawBytes {
			return "data:image/png;base64," + base64.StdEncoding.EncodeToString(raw)
		}
		return ""
	}
	b := img.Bounds()
	w, h := b.Dx(), b.Dy()
	if w <= 0 || h <= 0 {
		return ""
	}
	if w <= 48 && h <= 48 && len(raw) <= maxIconRawBytes {
		return "data:image/png;base64," + base64.StdEncoding.EncodeToString(raw)
	}
	resized := downscaleIconImage(img, targetIconPx)
	return encodeRGBAImageToDataURI(resized)
}

func encodeRGBAImageToDataURI(img image.Image) string {
	var buf bytes.Buffer
	enc := png.Encoder{CompressionLevel: png.BestCompression}
	if err := enc.Encode(&buf, img); err != nil {
		return ""
	}
	if buf.Len() == 0 || buf.Len() > maxIconRawBytes {
		return ""
	}
	return "data:image/png;base64," + base64.StdEncoding.EncodeToString(buf.Bytes())
}

// downscaleIconImage performs area-averaged downscaling into a square NRGBA target.
func downscaleIconImage(src image.Image, dstSize int) *image.NRGBA {
	sb := src.Bounds()
	sw, sh := sb.Dx(), sb.Dy()
	dst := image.NewNRGBA(image.Rect(0, 0, dstSize, dstSize))
	if sw <= 0 || sh <= 0 || dstSize <= 0 {
		return dst
	}
	for y := 0; y < dstSize; y++ {
		sy0 := sb.Min.Y + y*sh/dstSize
		sy1 := sb.Min.Y + (y+1)*sh/dstSize
		if sy1 <= sy0 {
			sy1 = sy0 + 1
		}
		if sy1 > sb.Max.Y {
			sy1 = sb.Max.Y
		}
		for x := 0; x < dstSize; x++ {
			sx0 := sb.Min.X + x*sw/dstSize
			sx1 := sb.Min.X + (x+1)*sw/dstSize
			if sx1 <= sx0 {
				sx1 = sx0 + 1
			}
			if sx1 > sb.Max.X {
				sx1 = sb.Max.X
			}
			var rSum, gSum, bSum, aSum, count uint64
			for py := sy0; py < sy1; py++ {
				for px := sx0; px < sx1; px++ {
					c := color.NRGBAModel.Convert(src.At(px, py)).(color.NRGBA)
					a := uint64(c.A)
					rSum += uint64(c.R) * a
					gSum += uint64(c.G) * a
					bSum += uint64(c.B) * a
					aSum += a
					count++
				}
			}
			if count == 0 || aSum == 0 {
				continue
			}
			dst.SetNRGBA(x, y, color.NRGBA{
				R: uint8(rSum / aSum),
				G: uint8(gSum / aSum),
				B: uint8(bSum / aSum),
				A: uint8(aSum / count),
			})
		}
	}
	return dst
}

func encodeIconFileToDataURI(path string) string {
	raw, err := os.ReadFile(path)
	if err != nil || len(raw) == 0 {
		return ""
	}
	lower := strings.ToLower(path)
	if strings.HasSuffix(lower, ".svg") {
		if len(raw) > maxIconRawBytes {
			return ""
		}
		if !bytes.Contains(bytes.ToLower(raw[:min(len(raw), 512)]), []byte("<svg")) {
			return ""
		}
		return "data:image/svg+xml;base64," + base64.StdEncoding.EncodeToString(raw)
	}
	if strings.HasSuffix(lower, ".png") {
		return encodePNGIconBytes(raw)
	}
	return ""
}

// extractICNSPNG extracts the best embedded PNG icon chunk from an Apple .icns file.
// Preference order favors small crisp icons (32px -> 64px -> 128px -> 256px) to minimize payload.
func extractICNSPNG(data []byte) []byte {
	if len(data) < 8 || string(data[:4]) != "icns" {
		return nil
	}
	totalLen := int(binary.BigEndian.Uint32(data[4:8]))
	if totalLen > len(data) {
		totalLen = len(data)
	}
	pngSig := []byte{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'}
	priority := map[string]int{
		"icp5": 1, // 32x32
		"ic11": 2, // 32x32@2x (64x64)
		"icp6": 3, // 64x64
		"ic07": 4, // 128x128
		"ic12": 5, // 64x64@2x
		"ic08": 6, // 256x256
		"ic13": 7, // 128x128@2x
		"icp4": 8, // 16x16
		"ic09": 9, // 512x512
	}
	bestRank := 999
	var bestChunk []byte

	pos := 8
	for pos+8 <= totalLen {
		tag := string(data[pos : pos+4])
		size := int(binary.BigEndian.Uint32(data[pos+4 : pos+8]))
		if size < 8 || pos+size > totalLen {
			break
		}
		payload := data[pos+8 : pos+size]
		if bytes.HasPrefix(payload, pngSig) {
			rank := 50
			if r, ok := priority[tag]; ok {
				rank = r
			}
			if rank < bestRank {
				bestRank = rank
				bestChunk = payload
			}
		}
		pos += size
	}
	return bestChunk
}

// parseXMLPlistStringValue extracts a simple top-level <key>...</key><string>...</string> value.
func parseXMLPlistStringValue(xmlText, key string) string {
	needle := "<key>" + key + "</key>"
	idx := strings.Index(xmlText, needle)
	if idx < 0 {
		return ""
	}
	rest := xmlText[idx+len(needle):]
	start := strings.Index(rest, "<string>")
	if start < 0 {
		return ""
	}
	rest = rest[start+len("<string>"):]
	end := strings.Index(rest, "</string>")
	if end < 0 {
		return ""
	}
	return strings.TrimSpace(rest[:end])
}
