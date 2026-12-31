package agentutil

import "testing"

func TestMagicTurnEffort(t *testing.T) {
	cases := []struct {
		text string
		want string
	}{
		{"ultrathink about the design", "high"},
		{"please ULTRATHINK this", "high"},
		{"run `ultrathink` in the shell", ""},
		{"```\nultrathink\n```\njust do it", ""},
		{"the counterultrathink word", ""},
		{"no keywords here", ""},
	}
	for _, c := range cases {
		if got := MagicTurnEffort(c.text); got != c.want {
			t.Errorf("MagicTurnEffort(%q) = %q, want %q", c.text, got, c.want)
		}
	}
}
