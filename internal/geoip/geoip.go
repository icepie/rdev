package geoip

import (
	"bytes"
	"compress/gzip"
	_ "embed"
	"fmt"
	"io"
	"net"
	"os"
	"strings"

	"github.com/oschwald/maxminddb-golang"
)

//go:embed data/geoip.mmdb.gz
var embeddedMMDBGz []byte

// Info holds normalized geolocation metadata for an IP address.
type Info struct {
	CountryCode string `json:"countryCode"`
	City        string `json:"city,omitempty"`
	CityZh      string `json:"cityZh,omitempty"`
	IsPrivate   bool   `json:"isPrivate,omitempty"`
}

// Resolver performs concurrency-safe offline IP geolocation lookups.
type Resolver struct {
	db     *maxminddb.Reader
	source string
}

// Open initializes a Resolver. If customPath is non-empty and readable, that MMDB
// file is opened directly (supporting MaxMind GeoLite2 Country/City, IPinfo/Nezha
// geoip.db, and DB-IP schemas). Otherwise, the embedded gzipped CC0 MMDB is loaded.
func Open(customPath string) (*Resolver, string, error) {
	if p := strings.TrimSpace(customPath); p != "" {
		db, err := openMMDBFile(p)
		if err != nil {
			return nil, "", fmt.Errorf("open geoip database %q: %w", p, err)
		}
		return &Resolver{db: db, source: p}, p, nil
	}
	return OpenEmbedded()
}

// OpenEmbedded loads the built-in compressed CC0 GeoIP MMDB into memory.
func OpenEmbedded() (*Resolver, string, error) {
	gr, err := gzip.NewReader(bytes.NewReader(embeddedMMDBGz))
	if err != nil {
		return nil, "", fmt.Errorf("gunzip embedded geoip db: %w", err)
	}
	defer gr.Close()
	raw, err := io.ReadAll(gr)
	if err != nil {
		return nil, "", fmt.Errorf("read embedded geoip db: %w", err)
	}
	db, err := maxminddb.FromBytes(raw)
	if err != nil {
		return nil, "", fmt.Errorf("parse embedded geoip db: %w", err)
	}
	return &Resolver{db: db, source: "embedded"}, "embedded", nil
}

func openMMDBFile(path string) (*maxminddb.Reader, error) {
	if strings.HasSuffix(strings.ToLower(path), ".gz") {
		f, err := os.Open(path)
		if err != nil {
			return nil, err
		}
		defer f.Close()
		gr, err := gzip.NewReader(f)
		if err != nil {
			return nil, err
		}
		defer gr.Close()
		raw, err := io.ReadAll(gr)
		if err != nil {
			return nil, err
		}
		return maxminddb.FromBytes(raw)
	}
	return maxminddb.Open(path)
}

// Source describes which GeoIP database backing this resolver uses.
func (r *Resolver) Source() string {
	if r == nil {
		return ""
	}
	return r.source
}

// Close releases underlying MMDB resources.
func (r *Resolver) Close() error {
	if r == nil || r.db == nil {
		return nil
	}
	return r.db.Close()
}

type mmdbRecord struct {
	Country           any    `maxminddb:"country"`
	CountryCodeFlat   string `maxminddb:"country_code"`
	RegisteredCountry struct {
		ISOCode string `maxminddb:"iso_code"`
	} `maxminddb:"registered_country"`
	City         any    `maxminddb:"city"`
	RegionFlat   string `maxminddb:"region"`
	Subdivisions []struct {
		Names map[string]string `maxminddb:"names"`
	} `maxminddb:"subdivisions"`
}

// Lookup resolves an IP string (IPv4, IPv6, or host:port) to a normalized Info.
// Returns nil when the address is empty, invalid, or unmapped.
func (r *Resolver) Lookup(rawIP string) *Info {
	ip := parseIP(rawIP)
	if ip == nil {
		return nil
	}
	if IsLocalIP(ip) {
		return &Info{
			CountryCode: "LAN",
			IsPrivate:   true,
		}
	}
	if r == nil || r.db == nil {
		return nil
	}
	var rec mmdbRecord
	if err := r.db.Lookup(ip, &rec); err != nil {
		return nil
	}
	cc := extractCountryCode(&rec)
	if !IsValidCountryCode(cc) {
		return nil
	}
	cityEn, cityZh := extractCityNames(&rec)
	return &Info{
		CountryCode: cc,
		City:        cityEn,
		CityZh:      cityZh,
	}
}

func extractCountryCode(rec *mmdbRecord) string {
	if rec == nil {
		return ""
	}
	switch v := rec.Country.(type) {
	case string:
		if cc := normalizeCountryCode(v); cc != "" {
			return cc
		}
	case map[string]any:
		if iso, ok := v["iso_code"].(string); ok {
			if cc := normalizeCountryCode(iso); cc != "" {
				return cc
			}
		}
		if iso, ok := v["code"].(string); ok {
			if cc := normalizeCountryCode(iso); cc != "" {
				return cc
			}
		}
	}
	if cc := normalizeCountryCode(rec.CountryCodeFlat); cc != "" {
		return cc
	}
	return normalizeCountryCode(rec.RegisteredCountry.ISOCode)
}

func extractCityNames(rec *mmdbRecord) (string, string) {
	if rec == nil {
		return "", ""
	}
	var en, zh string
	switch v := rec.City.(type) {
	case string:
		en = strings.TrimSpace(v)
	case map[string]any:
		if names, ok := v["names"].(map[string]any); ok {
			if s, ok := names["en"].(string); ok {
				en = strings.TrimSpace(s)
			}
			if s, ok := names["zh-CN"].(string); ok {
				zh = strings.TrimSpace(s)
			}
		}
	}
	if en == "" && zh == "" && len(rec.Subdivisions) > 0 {
		en = strings.TrimSpace(rec.Subdivisions[0].Names["en"])
		zh = strings.TrimSpace(rec.Subdivisions[0].Names["zh-CN"])
	}
	if en == "" && zh == "" && strings.TrimSpace(rec.RegionFlat) != "" {
		en = strings.TrimSpace(rec.RegionFlat)
	}
	return en, zh
}

func parseIP(raw string) net.IP {
	s := strings.TrimSpace(raw)
	if s == "" {
		return nil
	}
	if host, _, err := net.SplitHostPort(s); err == nil {
		s = host
	}
	s = strings.TrimPrefix(s, "[")
	s = strings.TrimSuffix(s, "]")
	if idx := strings.IndexByte(s, '%'); idx >= 0 {
		s = s[:idx]
	}
	ip := net.ParseIP(s)
	if ip == nil {
		return nil
	}
	if v4 := ip.To4(); v4 != nil {
		return v4
	}
	return ip
}

// IsLocalIP reports whether ip belongs to loopback, RFC1918 private networks,
// link-local ranges, CGNAT (100.64.0.0/10, e.g. Tailscale), or IPv6 ULA.
func IsLocalIP(ip net.IP) bool {
	if ip == nil {
		return false
	}
	if ip.IsLoopback() || ip.IsPrivate() || ip.IsLinkLocalUnicast() || ip.IsLinkLocalMulticast() || ip.IsUnspecified() {
		return true
	}
	if v4 := ip.To4(); v4 != nil {
		// RFC 6598 Shared Address Space (CGNAT / Tailscale 100.64.0.0/10)
		if v4[0] == 100 && v4[1] >= 64 && v4[1] <= 127 {
			return true
		}
	}
	return false
}

// NormalizeRegionCode validates and normalizes a user- or DB-supplied region code.
// Accepts 2-letter ISO 3166-1 alpha-2 codes (normalized to uppercase) or "LAN".
func NormalizeRegionCode(code string) string {
	s := strings.ToUpper(strings.TrimSpace(code))
	if s == "LAN" {
		return "LAN"
	}
	if IsValidCountryCode(s) {
		return s
	}
	return ""
}

func normalizeCountryCode(code string) string {
	s := strings.ToUpper(strings.TrimSpace(code))
	if IsValidCountryCode(s) {
		return s
	}
	return ""
}

// IsValidCountryCode reports whether s is a 2-letter uppercase ASCII country code.
func IsValidCountryCode(s string) bool {
	if len(s) != 2 {
		return false
	}
	return s[0] >= 'A' && s[0] <= 'Z' && s[1] >= 'A' && s[1] <= 'Z'
}
