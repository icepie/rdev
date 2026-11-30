package wincompat

import (
	"bytes"
	"io"
	"testing"

	"golang.org/x/text/encoding/simplifiedchinese"
)

type chunkedReader struct {
	chunks [][]byte
	idx    int
}

func (r *chunkedReader) Read(p []byte) (int, error) {
	if r.idx >= len(r.chunks) {
		return 0, io.EOF
	}
	n := copy(p, r.chunks[r.idx])
	r.idx++
	return n, nil
}

func TestDecodeOutputSplitUTF8(t *testing.T) {
	want := "hello 世界 🚀 end"
	raw := []byte(want)
	// Split every single byte so every multi-byte UTF-8 rune crosses Read boundaries.
	chunks := make([][]byte, len(raw))
	for i, b := range raw {
		chunks[i] = []byte{b}
	}
	got, err := io.ReadAll(DecodeOutput(&chunkedReader{chunks: chunks}))
	if err != nil {
		t.Fatalf("ReadAll: %v", err)
	}
	if string(got) != want {
		t.Fatalf("got %q, want %q", string(got), want)
	}
}

func TestDecodeOutputSplitGB18030(t *testing.T) {
	want := "中文输出测试123"
	gb, err := simplifiedchinese.GB18030.NewEncoder().Bytes([]byte(want))
	if err != nil {
		t.Fatalf("encode gb18030: %v", err)
	}
	// Split mid-character on 1-byte boundaries.
	chunks := make([][]byte, len(gb))
	for i, b := range gb {
		chunks[i] = []byte{b}
	}
	got, err := io.ReadAll(DecodeOutput(&chunkedReader{chunks: chunks}))
	if err != nil {
		t.Fatalf("ReadAll: %v", err)
	}
	if !bytes.Equal(got, []byte(want)) {
		t.Fatalf("got %q, want %q", string(got), want)
	}
}
