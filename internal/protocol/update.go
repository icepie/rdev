package protocol

// ClientUpdateResult reports the outcome of a server-triggered client self-update.
type ClientUpdateResult struct {
	Status         string `json:"status"` // "updating", "up_to_date", "unsupported", "legacy_unsupported", "error"
	CurrentVersion string `json:"currentVersion,omitempty"`
	TargetVersion  string `json:"targetVersion,omitempty"`
	TargetFlavor   string `json:"targetFlavor,omitempty"`
	Message        string `json:"message,omitempty"`
	DownloadURL    string `json:"downloadUrl,omitempty"`
}
