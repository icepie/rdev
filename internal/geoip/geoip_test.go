package geoip

import (
	"testing"
)

func TestOpenEmbeddedAndLookup(t *testing.T) {
	r, src, err := OpenEmbedded()
	if err != nil {
		t.Fatalf("OpenEmbedded failed: %v", err)
	}
	defer r.Close()
	if src != "embedded" {
		t.Fatalf("source = %q, want embedded", src)
	}

	// Well-known stable IP assignments across major regions.
	cases := []struct {
		ip   string
		want string
	}{
		{"114.114.114.114", "CN"},
		{"223.5.5.5", "CN"},
		{"8.8.8.8", "US"},
		{"2400:3200::1", "CN"},
		{"2001:4860:4860::8888", "US"},
	}
	for _, tc := range cases {
		info := r.Lookup(tc.ip)
		if info == nil {
			t.Errorf("Lookup(%q) = nil, want %s", tc.ip, tc.want)
			continue
		}
		if info.CountryCode != tc.want {
			t.Errorf("Lookup(%q) = %q, want %q", tc.ip, info.CountryCode, tc.want)
		}
		if info.IsPrivate {
			t.Errorf("Lookup(%q) unexpectedly marked private", tc.ip)
		}
	}
}

func TestLocalIPDetection(t *testing.T) {
	r, _, err := OpenEmbedded()
	if err != nil {
		t.Fatalf("OpenEmbedded failed: %v", err)
	}
	defer r.Close()

	locals := []string{
		"127.0.0.1",
		"::1",
		"192.168.1.44",
		"10.0.0.1",
		"172.16.5.9",
		"100.64.1.2",
		"100.127.255.1",
		"169.254.1.1",
		"fd12:3456:789a::1",
		"fe80::1%eth0",
		"192.168.1.10:54321",
		"[::ffff:192.168.1.5]:8080",
	}
	for _, raw := range locals {
		info := r.Lookup(raw)
		if info == nil || info.CountryCode != "LAN" || !info.IsPrivate {
			t.Errorf("Lookup(%q) = %+v, want LAN private", raw, info)
		}
	}

	// Non-CGNAT adjacent public IP must not be treated as local.
	if info := r.Lookup("100.128.0.1"); info != nil && info.IsPrivate {
		t.Errorf("100.128.0.1 should not be private: %+v", info)
	}
}

func TestInvalidAndEmptyIPs(t *testing.T) {
	r, _, err := OpenEmbedded()
	if err != nil {
		t.Fatalf("OpenEmbedded failed: %v", err)
	}
	defer r.Close()

	for _, raw := range []string{"", " ", "not-an-ip", "999.999.999.999"} {
		if info := r.Lookup(raw); info != nil {
			t.Errorf("Lookup(%q) = %+v, want nil", raw, info)
		}
	}
}

func TestNormalizeRegionCode(t *testing.T) {
	cases := map[string]string{
		"cn":    "CN",
		" hk ":  "HK",
		"US":    "US",
		"lan":   "LAN",
		"LAN":   "LAN",
		"":      "",
		"USA":   "",
		"12":    "",
		"C1":    "",
		"../cn": "",
	}
	for in, want := range cases {
		if got := NormalizeRegionCode(in); got != want {
			t.Errorf("NormalizeRegionCode(%q) = %q, want %q", in, got, want)
		}
	}
}
