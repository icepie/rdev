package ratelimit

import (
	"net/http/httptest"
	"testing"
	"time"
)

func TestOriginOK(t *testing.T) {
	cases := []struct {
		name   string
		host   string
		origin string
		want   bool
	}{
		{"no origin header (non-browser client)", "example.com:8080", "", true},
		{"matching origin", "example.com:8080", "http://example.com:8080", true},
		{"matching origin https", "example.com:8080", "https://example.com:8080", true},
		{"case-insensitive host", "Example.com:8080", "http://example.com:8080", true},
		{"different host", "example.com:8080", "http://evil.com:8080", false},
		{"different port", "example.com:8080", "http://example.com:9090", false},
		{"subdomain is not a match", "example.com:8080", "http://sub.example.com:8080", false},
		{"unparseable origin", "example.com:8080", "://not a url", false},
		{"origin without host", "example.com:8080", "null", false},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			r := httptest.NewRequest("GET", "http://"+tc.host+"/terminal", nil)
			if tc.origin != "" {
				r.Header.Set("Origin", tc.origin)
			}
			if got := OriginOK(r); got != tc.want {
				t.Fatalf("OriginOK(host=%q origin=%q) = %v, want %v", tc.host, tc.origin, got, tc.want)
			}
		})
	}
}

func TestAuthRateLimiterTriggersBackoffAndResets(t *testing.T) {
	now := time.Now()
	limiter := NewAuthLimiter()
	limiter.SetClock(func() time.Time { return now })

	const device = "dev-1"
	if d := limiter.Wait(device); d != 0 {
		t.Fatalf("initial Wait = %v, want 0", d)
	}

	// First failure imposes the base delay.
	if d := limiter.Fail(device); d != AuthFailBaseDelay {
		t.Fatalf("first Fail delay = %v, want %v", d, AuthFailBaseDelay)
	}
	if d := limiter.Wait(device); d <= 0 {
		t.Fatal("expected cooldown after first failure")
	}

	// Cooldown expires with time.
	now = now.Add(AuthFailBaseDelay + time.Millisecond)
	if d := limiter.Wait(device); d != 0 {
		t.Fatalf("Wait after cooldown = %v, want 0", d)
	}

	// Failures grow exponentially up to the cap.
	prev := time.Duration(0)
	for range 10 {
		d := limiter.Fail(device)
		if d > AuthFailMaxDelay {
			t.Fatalf("delay %v exceeds cap %v", d, AuthFailMaxDelay)
		}
		if d < prev {
			t.Fatalf("delay shrunk: %v < %v", d, prev)
		}
		prev = d
	}
	if prev != AuthFailMaxDelay {
		t.Fatalf("delay after many failures = %v, want capped %v", prev, AuthFailMaxDelay)
	}

	// Success clears the state.
	limiter.Success(device)
	if d := limiter.Wait(device); d != 0 {
		t.Fatalf("Wait after Success = %v, want 0", d)
	}
	if d := limiter.Fail(device); d != AuthFailBaseDelay {
		t.Fatalf("delay after reset = %v, want base %v", d, AuthFailBaseDelay)
	}
}

func TestAuthRateLimiterIsPerDevice(t *testing.T) {
	limiter := NewAuthLimiter()
	limiter.Fail("dev-a")
	if d := limiter.Wait("dev-b"); d != 0 {
		t.Fatalf("unrelated device throttled: Wait = %v", d)
	}
}
