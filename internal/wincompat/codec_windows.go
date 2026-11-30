package wincompat

import (
	"bytes"
	"io"
	"unicode/utf8"

	"golang.org/x/text/encoding/simplifiedchinese"
	"golang.org/x/text/transform"
)

// DecodeOutput converts Windows console output to UTF-8.
// WinPTY may already emit UTF-8, while pipe fallback and legacy console tools
// commonly emit CP936/GBK/GB18030. Prefer UTF-8 when the byte stream is valid;
// otherwise decode it as GB18030.
func DecodeOutput(r io.Reader) io.Reader {
	return &autoDecodeReader{r: r}
}

type autoDecodeReader struct {
	r       io.Reader
	buf     bytes.Buffer
	pending []byte
	raw     []byte
	decBuf  []byte
	work    []byte
	eofErr  error
}

func (r *autoDecodeReader) Read(p []byte) (int, error) {
	for {
		if r.buf.Len() > 0 {
			return r.buf.Read(p)
		}
		if r.eofErr != nil {
			if len(r.pending) > 0 {
				r.decodeChunk(r.pending, true)
				r.pending = r.pending[:0]
				if r.buf.Len() > 0 {
					return r.buf.Read(p)
				}
			}
			return 0, r.eofErr
		}

		need := max(len(p), 4096)
		if cap(r.raw) < need {
			r.raw = make([]byte, need)
		}
		raw := r.raw[:need]
		n, err := r.r.Read(raw)
		if err != nil {
			r.eofErr = err
		}
		if n == 0 && len(r.pending) == 0 {
			if err != nil {
				return 0, err
			}
			continue
		}

		var data []byte
		if len(r.pending) > 0 {
			r.work = append(r.work[:0], r.pending...)
			r.work = append(r.work, raw[:n]...)
			r.pending = r.pending[:0]
			data = r.work
		} else {
			data = raw[:n]
		}
		r.decodeChunk(data, err != nil)
		if r.buf.Len() > 0 {
			return r.buf.Read(p)
		}
		if err != nil {
			return 0, err
		}
	}
}

func (r *autoDecodeReader) decodeChunk(data []byte, atEOF bool) {
	if len(data) == 0 {
		return
	}
	if utf8.Valid(data) {
		r.buf.Write(data)
		return
	}
	if !atEOF {
		if prefixLen, ok := splitTrailingPartialUTF8(data); ok {
			if prefixLen > 0 {
				r.buf.Write(data[:prefixLen])
			}
			r.pending = append(r.pending[:0], data[prefixLen:]...)
			return
		}
	}
	need := len(data)*4 + 16
	if cap(r.decBuf) < need {
		r.decBuf = make([]byte, need)
	}
	dst := r.decBuf[:need]
	dec := simplifiedchinese.GB18030.NewDecoder()
	ndst, nsrc, decErr := dec.Transform(dst, data, atEOF)
	if decErr == nil {
		r.buf.Write(dst[:ndst])
		return
	}
	if decErr == transform.ErrShortSrc && !atEOF {
		if ndst > 0 {
			r.buf.Write(dst[:ndst])
		}
		r.pending = append(r.pending[:0], data[nsrc:]...)
		return
	}
	r.buf.Write(data)
}

// splitTrailingPartialUTF8 returns the prefix length if data is valid UTF-8
// followed by 1..3 bytes of a truncated multi-byte UTF-8 sequence.
func splitTrailingPartialUTF8(data []byte) (int, bool) {
	for i := len(data) - 1; i >= 0 && i >= len(data)-3; i-- {
		b := data[i]
		if b < utf8.RuneSelf {
			return 0, false
		}
		if b&0xC0 == 0xC0 {
			tail := data[i:]
			if !isPartialUTF8Prefix(tail) {
				return 0, false
			}
			if utf8.Valid(data[:i]) {
				return i, true
			}
			return 0, false
		}
	}
	return 0, false
}

func isPartialUTF8Prefix(tail []byte) bool {
	if len(tail) == 0 || len(tail) > 3 {
		return false
	}
	lead := tail[0]
	var expected int
	switch {
	case lead >= 0xC2 && lead <= 0xDF:
		expected = 2
	case lead >= 0xE0 && lead <= 0xEF:
		expected = 3
	case lead >= 0xF0 && lead <= 0xF4:
		expected = 4
	default:
		return false
	}
	if len(tail) >= expected {
		return false
	}
	for _, b := range tail[1:] {
		if b&0xC0 != 0x80 {
			return false
		}
	}
	return true
}

// EncodeInput converts UTF-8 terminal input into the legacy console code page.
func EncodeInput(w io.Writer) io.WriteCloser {
	return &crlfWriter{w: transform.NewWriter(w, simplifiedchinese.GB18030.NewEncoder())}
}

// NormalizeLineEndings keeps UTF-8 input intact and only adapts Enter for cmd.exe.
func NormalizeLineEndings(w io.Writer) io.WriteCloser {
	wc, ok := w.(io.WriteCloser)
	if !ok {
		wc = nopWriteCloser{Writer: w}
	}
	return &crlfWriter{w: wc}
}

type nopWriteCloser struct{ io.Writer }

func (nopWriteCloser) Close() error { return nil }

type crlfWriter struct {
	w      io.WriteCloser
	skipLF bool
}

func (w *crlfWriter) Write(p []byte) (int, error) {
	var out bytes.Buffer
	for _, b := range p {
		if w.skipLF {
			w.skipLF = false
			if b == '\n' {
				continue
			}
		}
		if b == '\r' {
			out.Write([]byte{'\r', '\n'})
			w.skipLF = true
			continue
		}
		out.WriteByte(b)
	}
	if out.Len() > 0 {
		if _, err := w.w.Write(out.Bytes()); err != nil {
			return 0, err
		}
	}
	return len(p), nil
}

func (w *crlfWriter) Close() error {
	return w.w.Close()
}
