package server

import (
	"encoding/json"
	"errors"
	"io"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
	"unicode"

	"rdev/internal/geoip"
)

const (
	maxRegionOverrides      = 100000
	maxRegionStoreBytes     = 16 << 20
	maxRegionLabelRunes     = 64
	maxRegionRequestBodyLen = 16 << 10
)

// DeviceRegion is the resolved region payload exposed to authenticated Web UI APIs.
type DeviceRegion struct {
	CountryCode string `json:"countryCode"`
	City        string `json:"city,omitempty"`
	CityZh      string `json:"cityZh,omitempty"`
	Label       string `json:"label,omitempty"`
	Source      string `json:"source"` // "manual" | "geoip" | "lan"
	IP          string `json:"ip,omitempty"`
}

type deviceRegionOverride struct {
	Key         string    `json:"key"`
	CountryCode string    `json:"countryCode,omitempty"`
	Label       string    `json:"label,omitempty"`
	UpdatedAt   time.Time `json:"updatedAt"`
}

type deviceRegionStore struct {
	mu        sync.Mutex
	loaded    bool
	overrides map[string]deviceRegionOverride
}

func (s *Server) regionStore() *deviceRegionStore {
	s.regionsOnce.Do(func() {
		if s.regions == nil {
			s.regions = &deviceRegionStore{overrides: make(map[string]deviceRegionOverride)}
		}
	})
	return s.regions
}

func (s *Server) regionStorePath() string {
	if strings.TrimSpace(s.DataDir) == "" {
		return ""
	}
	return filepath.Join(s.DataDir, "device-regions.json")
}

// InitGeoIP eagerly initializes the GeoIP resolver (explicit --geoip-db,
// <DataDir>/geoip.mmdb if present, or the built-in embedded database) and
// logs the active source.
func (s *Server) InitGeoIP() {
	r := s.geoIPResolver()
	if r != nil {
		log.Printf("GeoIP database loaded (%s)", r.Source())
	}
}

func (s *Server) geoIPResolver() *geoip.Resolver {
	s.geoOnce.Do(func() {
		customPath := strings.TrimSpace(s.GeoIPPath)
		if customPath == "" && strings.TrimSpace(s.DataDir) != "" {
			candidate := filepath.Join(s.DataDir, "geoip.mmdb")
			if info, err := os.Stat(candidate); err == nil && !info.IsDir() {
				customPath = candidate
			}
		}
		if customPath != "" {
			r, _, err := geoip.Open(customPath)
			if err == nil {
				s.geoResolver = r
				return
			}
			log.Printf("warning: failed to load custom GeoIP DB %q (%v); falling back to embedded DB", customPath, err)
		}
		r, _, err := geoip.OpenEmbedded()
		if err != nil {
			log.Printf("warning: embedded GeoIP DB unavailable: %v", err)
			return
		}
		s.geoResolver = r
	})
	return s.geoResolver
}

func (s *Server) lookupClientGeo(remoteIP string) *geoip.Info {
	if strings.TrimSpace(remoteIP) == "" {
		return nil
	}
	r := s.geoIPResolver()
	if r == nil {
		return nil
	}
	return r.Lookup(remoteIP)
}

func (s *Server) loadRegionStoreLocked(st *deviceRegionStore) {
	if st.loaded {
		return
	}
	st.loaded = true
	if st.overrides == nil {
		st.overrides = make(map[string]deviceRegionOverride)
	}
	path := s.regionStorePath()
	if path == "" {
		return
	}
	f, err := os.Open(path)
	if errors.Is(err, os.ErrNotExist) {
		return
	}
	if err != nil {
		log.Printf("warning: read device regions %s: %v", path, err)
		return
	}
	defer f.Close()
	b, err := io.ReadAll(io.LimitReader(f, maxRegionStoreBytes+1))
	if err != nil || len(b) > maxRegionStoreBytes {
		return
	}
	var disk struct {
		Overrides []deviceRegionOverride `json:"overrides"`
	}
	if err := json.Unmarshal(b, &disk); err != nil {
		log.Printf("warning: parse device regions %s: %v", path, err)
		return
	}
	for _, ov := range disk.Overrides {
		if ov.Key == "" {
			continue
		}
		ov.CountryCode = geoip.NormalizeRegionCode(ov.CountryCode)
		ov.Label = sanitizeRegionLabel(ov.Label)
		if ov.CountryCode == "" && ov.Label == "" {
			continue
		}
		st.overrides[ov.Key] = ov
	}
}

func (s *Server) persistRegionStoreLocked(st *deviceRegionStore) error {
	path := s.regionStorePath()
	if path == "" {
		return nil
	}
	if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
		return err
	}
	items := make([]deviceRegionOverride, 0, len(st.overrides))
	for _, ov := range st.overrides {
		items = append(items, ov)
	}
	sort.Slice(items, func(i, j int) bool { return items[i].Key < items[j].Key })
	b, err := json.MarshalIndent(struct {
		Overrides []deviceRegionOverride `json:"overrides"`
	}{items}, "", "  ")
	if err != nil {
		return err
	}
	if len(b) > maxRegionStoreBytes {
		return errors.New("device regions store exceeds size limit")
	}
	f, err := os.CreateTemp(filepath.Dir(path), ".device-regions-*")
	if err != nil {
		return err
	}
	tmp := f.Name()
	if _, err = f.Write(b); err == nil {
		err = f.Sync()
	}
	closeErr := f.Close()
	if err == nil {
		err = closeErr
	}
	if err == nil {
		err = os.Rename(tmp, path)
	}
	if err == nil {
		err = syncScheduleDirectory(path)
	}
	if err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return nil
}

func deviceRegionKeys(c *ClientConn) (primary string, fallback string) {
	if c == nil {
		return "", ""
	}
	if id := strings.TrimSpace(c.DeviceIdentity); id != "" {
		return "identity:" + id, "id:" + c.ID
	}
	if c.ID != "" {
		return "id:" + c.ID, ""
	}
	return "", ""
}

func (s *Server) getRegionOverride(c *ClientConn) (deviceRegionOverride, bool) {
	primary, fallback := deviceRegionKeys(c)
	if primary == "" {
		return deviceRegionOverride{}, false
	}
	st := s.regionStore()
	st.mu.Lock()
	defer st.mu.Unlock()
	s.loadRegionStoreLocked(st)
	if ov, ok := st.overrides[primary]; ok {
		return ov, true
	}
	if fallback != "" {
		if ov, ok := st.overrides[fallback]; ok {
			return ov, true
		}
	}
	return deviceRegionOverride{}, false
}

// resolveClientRegion merges any manual override with the client's GeoIP lookup.
func (s *Server) resolveClientRegion(c *ClientConn) *DeviceRegion {
	if c == nil {
		return nil
	}
	c.mu.Lock()
	geo := c.Geo
	remoteIP := c.RemoteIP
	c.mu.Unlock()

	ov, hasOverride := s.getRegionOverride(c)

	var cc, city, cityZh, source string
	if geo != nil && geo.CountryCode != "" {
		cc = geo.CountryCode
		city = geo.City
		cityZh = geo.CityZh
		if geo.IsPrivate || cc == "LAN" {
			source = "lan"
		} else {
			source = "geoip"
		}
	}

	label := ""
	if hasOverride {
		if ov.CountryCode != "" {
			cc = ov.CountryCode
			source = "manual"
		}
		if ov.Label != "" {
			label = ov.Label
			if source == "" {
				source = "manual"
			}
		}
	}

	if cc == "" && label == "" {
		return nil
	}
	return &DeviceRegion{
		CountryCode: cc,
		City:        city,
		CityZh:      cityZh,
		Label:       label,
		Source:      source,
		IP:          remoteIP,
	}
}

func sanitizeRegionLabel(raw string) string {
	var b strings.Builder
	count := 0
	for _, r := range strings.TrimSpace(raw) {
		if unicode.IsControl(r) {
			continue
		}
		if count >= maxRegionLabelRunes {
			break
		}
		b.WriteRune(r)
		count++
	}
	return strings.TrimSpace(b.String())
}

// HandleClientRegionAPI lets administrators manually assign or clear a device's
// region code and optional custom label (e.g. datacenter / ISP note).
func (s *Server) HandleClientRegionAPI(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) || !requireOrigin(w, r) {
		return
	}
	if r.Method != http.MethodPut && r.Method != http.MethodPost {
		w.Header().Set("Allow", http.MethodPut)
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	var req struct {
		DeviceID    string `json:"deviceId"`
		CountryCode string `json:"countryCode"`
		Label       string `json:"label"`
		Clear       bool   `json:"clear"`
	}
	body, err := io.ReadAll(io.LimitReader(r.Body, maxRegionRequestBodyLen+1))
	if err != nil {
		http.Error(w, "failed to read request body", http.StatusBadRequest)
		return
	}
	if len(body) > maxRegionRequestBodyLen {
		http.Error(w, "request body too large", http.StatusRequestEntityTooLarge)
		return
	}
	if err := json.Unmarshal(body, &req); err != nil {
		http.Error(w, "invalid JSON payload", http.StatusBadRequest)
		return
	}

	deviceID := strings.TrimSpace(req.DeviceID)
	if !validClientID(deviceID) {
		http.Error(w, "invalid deviceId", http.StatusBadRequest)
		return
	}

	rawCC := strings.TrimSpace(req.CountryCode)
	cc := ""
	if rawCC != "" {
		cc = geoip.NormalizeRegionCode(rawCC)
		if cc == "" {
			http.Error(w, "invalid countryCode (use 2-letter ISO code or LAN)", http.StatusBadRequest)
			return
		}
	}
	label := sanitizeRegionLabel(req.Label)
	clearOverride := req.Clear || (cc == "" && label == "")

	client, _ := s.GetClient(deviceID)
	primaryKey, fallbackKey := deviceRegionKeys(client)
	if primaryKey == "" {
		primaryKey = "id:" + deviceID
	}

	st := s.regionStore()
	st.mu.Lock()
	s.loadRegionStoreLocked(st)
	if clearOverride {
		delete(st.overrides, primaryKey)
		if fallbackKey != "" {
			delete(st.overrides, fallbackKey)
		}
	} else {
		if len(st.overrides) >= maxRegionOverrides {
			if _, exists := st.overrides[primaryKey]; !exists {
				st.mu.Unlock()
				http.Error(w, "region override limit reached", http.StatusInsufficientStorage)
				return
			}
		}
		st.overrides[primaryKey] = deviceRegionOverride{
			Key:         primaryKey,
			CountryCode: cc,
			Label:       label,
			UpdatedAt:   time.Now().UTC(),
		}
		if fallbackKey != "" && fallbackKey != primaryKey {
			delete(st.overrides, fallbackKey)
		}
	}
	persistErr := s.persistRegionStoreLocked(st)
	st.mu.Unlock()

	if persistErr != nil {
		log.Printf("device region persist failed: %v", persistErr)
		http.Error(w, "failed to save region", http.StatusInternalServerError)
		return
	}

	s.mu.Lock()
	s.notifyDeviceWatchersLocked()
	s.mu.Unlock()

	var resolved *DeviceRegion
	if client != nil {
		resolved = s.resolveClientRegion(client)
	} else if !clearOverride {
		resolved = &DeviceRegion{
			CountryCode: cc,
			Label:       label,
			Source:      "manual",
		}
	}

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"deviceId": deviceID,
		"region":   resolved,
	})
}
