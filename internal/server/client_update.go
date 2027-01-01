package server

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"log"
	"net/http"
	"strconv"
	"strings"
	"time"

	"rdev/internal/protocol"
	"rdev/internal/updater"
)

const clientUpdateTimeout = 180 * time.Second

type clientUpdateWaiter struct {
	clientID string
	ch       chan *protocol.ClientUpdateResult
}

func (s *Server) handleClientUpdateResult(client *ClientConn, msg *protocol.Message) {
	if client == nil || msg == nil || msg.RequestID == "" {
		return
	}
	res := msg.ClientUpdateResult
	if res == nil {
		res = &protocol.ClientUpdateResult{
			Status:  "error",
			Message: msg.Error,
		}
	}
	s.clientUpdateMu.Lock()
	waiter, ok := s.clientUpdateWaiters[msg.RequestID]
	if ok && waiter.clientID == client.ID {
		delete(s.clientUpdateWaiters, msg.RequestID)
	} else {
		ok = false
	}
	s.clientUpdateMu.Unlock()
	if ok && waiter.ch != nil {
		select {
		case waiter.ch <- res:
		default:
		}
	}
}

// HandleClientUpdate triggers a remote verified self-update on a connected client.
func (s *Server) HandleClientUpdate(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) || !requireOrigin(w, r) {
		return
	}
	if r.Method != http.MethodPost {
		w.Header().Set("Allow", http.MethodPost)
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	var body struct {
		Device string `json:"device"`
		Target string `json:"target,omitempty"`
		Flavor string `json:"flavor,omitempty"`
	}
	if r.Body != nil {
		_ = json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096)).Decode(&body)
	}
	deviceID := strings.TrimSpace(body.Device)
	if deviceID == "" {
		deviceID = strings.TrimSpace(r.URL.Query().Get("device"))
	}
	if deviceID == "" {
		http.Error(w, "missing device parameter", http.StatusBadRequest)
		return
	}
	rawFlavor := strings.TrimSpace(body.Flavor)
	if rawFlavor == "" {
		rawFlavor = strings.TrimSpace(r.URL.Query().Get("flavor"))
	}
	targetFlavor, err := updater.NormalizeFlavor(rawFlavor)
	if err != nil {
		writeClientUpdateJSON(w, http.StatusBadRequest, &protocol.ClientUpdateResult{
			Status:  "error",
			Message: err.Error(),
		})
		return
	}

	client, ok := s.GetClient(deviceID)
	if !ok {
		writeClientUpdateJSON(w, http.StatusNotFound, &protocol.ClientUpdateResult{
			Status:  "error",
			Message: "device offline",
		})
		return
	}
	currentVersion := nativeClientVersion(client)
	currentFlavor := clientFlavor(client)
	switchingFlavor := targetFlavor != "" && targetFlavor != currentFlavor

	target := strings.TrimSpace(body.Target)
	latestTag := target
	if latestTag == "" || latestTag == "latest" {
		if tag, _ := s.latestReleaseTag(r.Context()); tag != "" {
			latestTag = tag
		}
	}

	if clientOS(client) == "android" {
		writeClientUpdateJSON(w, http.StatusOK, &protocol.ClientUpdateResult{
			Status:         "unsupported",
			CurrentVersion: currentVersion,
			TargetVersion:  latestTag,
			TargetFlavor:   targetFlavor,
			Message:        "Android APK requires manual installation",
			DownloadURL:    "/download-release?asset=rdev-android-universal.apk&tag=latest",
		})
		return
	}

	if switchingFlavor {
		supported := false
		for _, f := range availableClientFlavors(client) {
			if f == targetFlavor {
				supported = true
				break
			}
		}
		if !supported {
			writeClientUpdateJSON(w, http.StatusOK, &protocol.ClientUpdateResult{
				Status:         "unsupported",
				CurrentVersion: currentVersion,
				TargetVersion:  latestTag,
				TargetFlavor:   targetFlavor,
				Message:        "target client flavor is not available for this platform",
			})
			return
		}
	}

	if !client.CanSelfUpdate {
		v := strings.TrimSpace(currentVersion)
		if v == "" || v == "dev" || strings.HasSuffix(v, "/dev") {
			writeClientUpdateJSON(w, http.StatusOK, &protocol.ClientUpdateResult{
				Status:         "unsupported",
				CurrentVersion: currentVersion,
				TargetVersion:  latestTag,
				TargetFlavor:   targetFlavor,
				Message:        "development builds cannot self-update",
			})
			return
		}
		writeClientUpdateJSON(w, http.StatusOK, &protocol.ClientUpdateResult{
			Status:         "legacy_unsupported",
			CurrentVersion: currentVersion,
			TargetVersion:  latestTag,
			TargetFlavor:   targetFlavor,
			Message:        "client version does not support remote self-update yet",
		})
		return
	}

	if switchingFlavor && !client.CanSwitchFlavor {
		writeClientUpdateJSON(w, http.StatusOK, &protocol.ClientUpdateResult{
			Status:         "unsupported",
			CurrentVersion: currentVersion,
			TargetVersion:  latestTag,
			TargetFlavor:   targetFlavor,
			Message:        "client version does not support flavor switching yet; update the client first",
		})
		return
	}

	reqID := newClientUpdateRequestID()
	replyCh := make(chan *protocol.ClientUpdateResult, 1)

	s.clientUpdateMu.Lock()
	if s.clientUpdateWaiters == nil {
		s.clientUpdateWaiters = make(map[string]clientUpdateWaiter)
	}
	s.clientUpdateWaiters[reqID] = clientUpdateWaiter{clientID: client.ID, ch: replyCh}
	s.clientUpdateMu.Unlock()

	defer func() {
		s.clientUpdateMu.Lock()
		delete(s.clientUpdateWaiters, reqID)
		s.clientUpdateMu.Unlock()
	}()

	serverBaseURL := deriveRequestHTTPBase(r)
	if serverBaseURL == "" {
		serverBaseURL, _ = s.serverUpdateTarget()
	}
	log.Printf("client update dispatch: device=%s current=%s target=%s flavor=%s base=%s serverOnly=%v",
		client.ID, currentVersion, target, targetFlavor, serverBaseURL, s.ReleaseDir != "")
	if err := client.Send(&protocol.Message{
		Type:             protocol.MsgClientUpdate,
		RequestID:        reqID,
		UpdateTarget:     target,
		UpdateFlavor:     targetFlavor,
		UpdateServerURL:  serverBaseURL,
		ServerUpdateOnly: s.ReleaseDir != "",
	}); err != nil {
		log.Printf("client update send failed: device=%s flavor=%s err=%v", client.ID, targetFlavor, err)
		writeClientUpdateJSON(w, http.StatusBadGateway, &protocol.ClientUpdateResult{
			Status:         "error",
			CurrentVersion: currentVersion,
			Message:        "failed to reach device",
		})
		return
	}

	timer := time.NewTimer(clientUpdateTimeout)
	defer timer.Stop()

	select {
	case res := <-replyCh:
		if res.CurrentVersion == "" {
			res.CurrentVersion = currentVersion
		} else {
			res.CurrentVersion = displayClientVersion(res.CurrentVersion)
		}
		if res.TargetVersion == "" && latestTag != "" && res.Status != "error" {
			res.TargetVersion = latestTag
		}
		if res.TargetFlavor == "" && targetFlavor != "" {
			res.TargetFlavor = targetFlavor
		}
		log.Printf("client update result: device=%s status=%s target=%s flavor=%s msg=%q",
			client.ID, res.Status, res.TargetVersion, res.TargetFlavor, res.Message)
		writeClientUpdateJSON(w, http.StatusOK, res)
	case <-r.Context().Done():
		log.Printf("client update canceled by caller: device=%s flavor=%s", client.ID, targetFlavor)
		return
	case <-timer.C:
		log.Printf("client update timeout: device=%s flavor=%s after %s", client.ID, targetFlavor, clientUpdateTimeout)
		writeClientUpdateJSON(w, http.StatusGatewayTimeout, &protocol.ClientUpdateResult{
			Status:         "error",
			CurrentVersion: currentVersion,
			TargetVersion:  latestTag,
			Message:        "client update timed out",
		})
	}
}

func writeClientUpdateJSON(w http.ResponseWriter, statusCode int, res *protocol.ClientUpdateResult) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(statusCode)
	_ = json.NewEncoder(w).Encode(res)
}

func deriveRequestHTTPBase(r *http.Request) string {
	host := strings.TrimSpace(r.Host)
	if host == "" {
		return ""
	}
	scheme := "http"
	if r.TLS != nil || strings.EqualFold(strings.TrimSpace(strings.Split(r.Header.Get("X-Forwarded-Proto"), ",")[0]), "https") {
		scheme = "https"
	}
	return scheme + "://" + host
}

func newClientUpdateRequestID() string {
	var b [8]byte
	if _, err := rand.Read(b[:]); err == nil {
		return "upd-" + hex.EncodeToString(b[:])
	}
	return "upd-" + strconv.FormatInt(time.Now().UnixNano(), 36)
}
