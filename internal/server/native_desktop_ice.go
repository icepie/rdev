package server

import (
	"crypto/hmac"
	"crypto/sha1"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"net/http"
	"time"

	"rdev/internal/protocol"
)

// NativeDesktopICEConfig configures TURN for the NX browser viewer.
type NativeDesktopICEConfig struct {
	TurnURL          string
	TurnSharedSecret string
	DeviceTurnURLs   map[string]string
	DeviceTurnSecret string
}

const nativeDesktopTURNCredentialTTL = 10 * time.Minute

func (s *Server) serveNativeDesktopICE(w http.ResponseWriter, deviceID string) {
	config := s.NativeDesktopICE
	turnURL, turnSecret := config.TurnURL, config.TurnSharedSecret
	servers := append([]protocol.IceServer{}, s.webRTCICEServers()...)
	var policy string
	if deviceTurnURL := config.DeviceTurnURLs[deviceID]; deviceTurnURL != "" && config.DeviceTurnSecret != "" {
		turnURL, turnSecret = deviceTurnURL, config.DeviceTurnSecret
		servers = []protocol.IceServer{}
		policy = "relay"
	}
	if turnURL != "" && turnSecret != "" {
		expires := time.Now().Add(nativeDesktopTURNCredentialTTL).Unix()
		username := fmt.Sprintf("%d:rdev-nx", expires)
		mac := hmac.New(sha1.New, []byte(turnSecret))
		_, _ = mac.Write([]byte(username))
		servers = append(servers, protocol.IceServer{
			URLs: []string{turnURL}, Username: username,
			Credential: base64.StdEncoding.EncodeToString(mac.Sum(nil)),
		})
	}

	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	_ = json.NewEncoder(w).Encode(struct {
		IceServers         []protocol.IceServer `json:"iceServers"`
		ICETransportPolicy string               `json:"iceTransportPolicy,omitempty"`
	}{IceServers: servers, ICETransportPolicy: policy})
}
