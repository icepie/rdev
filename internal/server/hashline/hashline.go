package hashline

// Hashline anchors (ported from omp's pi-edit hashline mode): read_file can
// prefix every line with a stable `N#hash|` anchor; edit then accepts
// line-based patches referencing those anchors. Anchors are verified against
// the file's current bytes before applying — a stale anchor rejects the
// patch before it corrupts anything and reports the fresh anchors so the
// model can retry without re-reading the whole file.

import (
	"fmt"
	"hash/fnv"
	"strconv"
	"strings"
)

// DefaultReadLines caps how many lines one read returns without an explicit
// limit, so a 10k-line file doesn't dump wholesale into context.
const DefaultReadLines = 2000

// AnchorHash returns the short content hash of one line (trailing \r
// stripped so CRLF files share anchors with LF reads).
func AnchorHash(line string) uint32 {
	h := fnv.New32a()
	_, _ = h.Write([]byte(strings.TrimSuffix(line, "\r")))
	return h.Sum32()
}

// FormatAnchor renders the `N#hash` anchor token for 1-based line n.
func FormatAnchor(n int, line string) string {
	return fmt.Sprintf("%d#%08x", n, AnchorHash(line))
}

// ParseAnchor parses an `N#hash` token into its line number and hash.
func ParseAnchor(tok string) (n int, hash uint32, err error) {
	i := strings.IndexByte(tok, '#')
	if i <= 0 {
		return 0, 0, fmt.Errorf("malformed anchor %q (want N#hash)", tok)
	}
	n, err = strconv.Atoi(tok[:i])
	if err != nil || n < 1 {
		return 0, 0, fmt.Errorf("malformed anchor %q (bad line number)", tok)
	}
	v, perr := strconv.ParseUint(strings.TrimPrefix(tok[i+1:], "0x"), 16, 32)
	if perr != nil {
		return 0, 0, fmt.Errorf("malformed anchor %q (bad hash)", tok)
	}
	return n, uint32(v), nil
}

// SplitLines splits s into lines without keeping terminators; a trailing
// newline does not produce a phantom empty final line.
func SplitLines(s string) []string {
	if s == "" {
		return nil
	}
	lines := strings.Split(s, "\n")
	if lines[len(lines)-1] == "" {
		lines = lines[:len(lines)-1]
	}
	return lines
}

// VerifyAnchor checks that lines[n-1] exists and hashes to want.
func VerifyAnchor(lines []string, n int, want uint32) error {
	if n < 1 || n > len(lines) {
		return fmt.Errorf("line %d out of range (file has %d lines)", n, len(lines))
	}
	if got := AnchorHash(lines[n-1]); got != want {
		return fmt.Errorf("stale anchor at line %d: expected #%08x, current is #%08x — re-read the file (read_file anchors:true) and retry", n, want, got)
	}
	return nil
}

// EditArg is the wire shape of one hashline patch in the edit tool's
// line_edits argument.
type EditArg struct {
	Start     string `json:"start"`
	End       string `json:"end"`
	NewString string `json:"new_string"`
}

// ApplyEdits parses, verifies and applies hashline patches to content,
// returning the new content and the number of patches applied.
// A trailing newline is preserved when the original had one.
func ApplyEdits(content string, args []EditArg) (string, int, error) {
	if len(args) == 0 {
		return "", 0, fmt.Errorf("line_edits must not be empty")
	}
	edits := make([]LineEdit, len(args))
	for i, a := range args {
		sn, sh, err := ParseAnchor(a.Start)
		if err != nil {
			return "", 0, err
		}
		en, eh := sn, sh
		if a.End != "" && a.End != a.Start {
			en, eh, err = ParseAnchor(a.End)
			if err != nil {
				return "", 0, err
			}
		}
		edits[i] = LineEdit{Start: sn, End: en, StartHash: sh, EndHash: eh, New: SplitLines(a.NewString)}
	}
	lines, err := ApplyLineEdits(SplitLines(content), edits)
	if err != nil {
		return "", 0, err
	}
	out := strings.Join(lines, "\n")
	if strings.HasSuffix(content, "\n") || content == "" {
		out += "\n"
	}
	return out, len(edits), nil
}

// LineEdit is one hashline patch: replace lines start..end (inclusive,
// 1-based) with New. End==Start replaces a single line; New may span
// multiple lines or be empty (deletion).
type LineEdit struct {
	Start     int
	End       int
	StartHash uint32
	EndHash   uint32
	New       []string
}

// ApplyLineEdits verifies all anchors against lines, then applies the edits
// bottom-up so earlier line numbers stay valid. Returns the new lines.
func ApplyLineEdits(lines []string, edits []LineEdit) ([]string, error) {
	for _, e := range edits {
		if e.End < e.Start {
			return nil, fmt.Errorf("line edit %d..%d: end before start", e.Start, e.End)
		}
		if err := VerifyAnchor(lines, e.Start, e.StartHash); err != nil {
			return nil, err
		}
		if err := VerifyAnchor(lines, e.End, e.EndHash); err != nil {
			return nil, err
		}
	}
	// Overlap check (same start line or crossing ranges).
	for i := range edits {
		for j := i + 1; j < len(edits); j++ {
			a, b := edits[i], edits[j]
			if a.Start <= b.End && b.Start <= a.End {
				return nil, fmt.Errorf("overlapping line edits %d..%d and %d..%d", a.Start, a.End, b.Start, b.End)
			}
		}
	}
	// Bottom-up: highest start first.
	order := make([]int, len(edits))
	for i := range order {
		order[i] = i
	}
	for i := range order {
		for j := i + 1; j < len(order); j++ {
			if edits[order[j]].Start > edits[order[i]].Start {
				order[i], order[j] = order[j], order[i]
			}
		}
	}
	out := lines
	for _, idx := range order {
		e := edits[idx]
		next := make([]string, 0, len(out)-(e.End-e.Start+1)+len(e.New))
		next = append(next, out[:e.Start-1]...)
		next = append(next, e.New...)
		next = append(next, out[e.End:]...)
		out = next
	}
	return out, nil
}

// FormatReadLines applies offset/limit paging and optional hashline anchors
// to downloaded text. A truncated read reports the kept window and the
// remaining line count so the model can page further.
func FormatReadLines(content string, offset, limit int, anchors bool) string {
	lines := SplitLines(content)
	total := len(lines)
	if offset <= 0 {
		offset = 1
	}
	if offset > total {
		return fmt.Sprintf("[file has %d lines; offset %d is past the end]", total, offset)
	}
	if limit <= 0 {
		limit = DefaultReadLines
	}
	end := offset + limit - 1
	if end > total {
		end = total
	}
	window := lines[offset-1 : end]

	var b strings.Builder
	if anchors {
		for i, line := range window {
			fmt.Fprintf(&b, "%s|%s\n", FormatAnchor(offset+i, line), line)
		}
	} else {
		for _, line := range window {
			b.WriteString(line)
			b.WriteByte('\n')
		}
	}
	if offset > 1 || end < total {
		fmt.Fprintf(&b, "[lines %d-%d of %d", offset, end, total)
		if end < total {
			fmt.Fprintf(&b, "; %d more — continue with offset=%d", total-end, end+1)
		}
		b.WriteString("]\n")
	}
	return b.String()
}
