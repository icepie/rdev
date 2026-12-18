//go:build !nogui && !android && ((linux && (amd64 || arm64)) || (darwin && (amd64 || arm64)) || (windows && (amd64 || arm64)))

package clientui

import "github.com/egoist/mygo/ui"

// applyModernTheme aligns RDev's Go desktop UI with the modern high-contrast
// palette used in nicecode-tools and Winc.
func applyModernTheme(c *ui.Context, mode string) {
	switch mode {
	case "light":
		c.SetTheme(ui.LightTheme())
	case "dark":
		c.SetTheme(ui.DarkTheme())
	}
	t := *c.Theme()
	t.Accent = ui.Hex("#2563eb")
	t.AccentHover = ui.Hex("#3b82f6")
	t.AccentPressed = ui.Hex("#1d4ed8")
	t.AccentText = ui.Hex("#ffffff")
	t.InactiveAccent = t.Accent
	t.Selection = t.Accent.Alpha(0.22)
	t.Focus = t.Accent
	t.Radius = 9
	if t.Dark {
		t.Background = ui.Hex("#161618")
		t.Surface = ui.Hex("#222225")
		t.SurfaceHover = ui.Hex("#2c2c30")
		t.SurfacePressed = ui.Hex("#343438")
		t.Border = ui.Hex("#38383d")
		t.Text = ui.Hex("#fcfcfc")
		t.TextMuted = ui.Hex("#a1a1aa")
		t.Accent = ui.Hex("#3b82f6")
		t.InactiveAccent = t.Accent
		t.Inverse = ui.Hex("#111113")
		t.InverseText = ui.Hex("#d4d4d8")
	} else {
		t.Background = ui.Hex("#f6f6f7")
		t.Surface = ui.Hex("#ffffff")
		t.SurfaceHover = ui.Hex("#f0f0f2")
		t.SurfacePressed = ui.Hex("#e7e7eb")
		t.Border = ui.Hex("#e1e1e5")
		t.Text = ui.Hex("#18181b")
		t.TextMuted = ui.Hex("#4b5563")
		t.Inverse = ui.Hex("#18181b")
		t.InverseText = ui.Hex("#d4d4d8")
	}
	c.SetTheme(&t)
}

func statusColor(state string, dark bool) ui.Color {
	switch state {
	case "connected":
		if dark {
			return ui.Hex("#22c55e")
		}
		return ui.Hex("#16a34a")
	case "connecting", "reconnecting":
		if dark {
			return ui.Hex("#f59e0b")
		}
		return ui.Hex("#d97706")
	case "replaced":
		if dark {
			return ui.Hex("#ef4444")
		}
		return ui.Hex("#dc2626")
	default:
		if dark {
			return ui.Hex("#71717a")
		}
		return ui.Hex("#9ca3af")
	}
}
