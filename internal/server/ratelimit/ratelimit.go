package ratelimit

import (
	"net"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"time"
)

const (
	// AuthFailBaseDelay is the initial cooldown after a failed authentication attempt.
	AuthFailBaseDelay = 200 * time.Millisecond
	// AuthFailMaxDelay caps exponential backoff for repeated auth failures.
	AuthFailMaxDelay = 5 * time.Second
	// AuthLimiterMaxKeys bounds tracked auth failure keys.
	AuthLimiterMaxKeys = 4096
	// AuthLimiterStaleTTL is the idle duration after which expired failure entries are evicted.
	AuthLimiterStaleTTL = 15 * time.Minute

	// EnrollBurstPerIP is the initial burst allowance for new device enrollments per IP.
	EnrollBurstPerIP = 20.0
	// EnrollRefillPerSec is the sustained refill rate (20 new identities/min).
	EnrollRefillPerSec = 1.0 / 3.0
	// EnrollMaxBuckets bounds tracked per-IP enrollment token buckets.
	EnrollMaxBuckets = 4096
)

// OriginOK guards WebSocket upgrades against cross-site WebSocket hijacking
// (browsers send Origin but do not enforce CORS on WS upgrades). Non-browser
// clients (CLI, curl) send no Origin header and are allowed; when Origin is
// present its host must match the request Host exactly.
func OriginOK(r *http.Request) bool {
	origin := r.Header.Get("Origin")
	if origin == "" {
		return true
	}
	u, err := url.Parse(origin)
	if err != nil || u.Host == "" {
		return false
	}
	return strings.EqualFold(u.Host, r.Host)
}

// RequireOrigin rejects WebSocket upgrade requests with a foreign Origin.
func RequireOrigin(w http.ResponseWriter, r *http.Request) bool {
	if OriginOK(r) {
		return true
	}
	http.Error(w, "forbidden origin", http.StatusForbidden)
	return false
}

// RemoteAddrIP extracts the host/IP portion from a net.Addr.
func RemoteAddrIP(addr net.Addr) string {
	if addr == nil {
		return ""
	}
	raw := strings.TrimSpace(addr.String())
	if raw == "" {
		return ""
	}
	if host, _, err := net.SplitHostPort(raw); err == nil {
		return host
	}
	return raw
}

// RequestClientIP determines the client's IP address from an HTTP request,
// honoring proxy headers only when the immediate peer is loopback.
func RequestClientIP(r *http.Request) string {
	if r == nil {
		return ""
	}
	host := strings.TrimSpace(r.RemoteAddr)
	if h, _, err := net.SplitHostPort(host); err == nil {
		host = h
	}
	ip := net.ParseIP(host)
	if ip != nil && ip.IsLoopback() {
		// Behind a local reverse proxy (e.g. Caddy, Nginx, or cloudflared on
		// 127.0.0.1), prefer CF-Connecting-IP when present, then the rightmost
		// valid X-Forwarded-For entry (preventing client-supplied XFF spoofing),
		// then X-Real-IP.
		if cfip := strings.TrimSpace(r.Header.Get("CF-Connecting-IP")); cfip != "" {
			if parsed := net.ParseIP(cfip); parsed != nil {
				return parsed.String()
			}
		}
		if xff := strings.TrimSpace(r.Header.Get("X-Forwarded-For")); xff != "" {
			parts := strings.Split(xff, ",")
			for i := len(parts) - 1; i >= 0; i-- {
				candidate := strings.TrimSpace(parts[i])
				if parsed := net.ParseIP(candidate); parsed != nil {
					return parsed.String()
				}
			}
		}
		if xri := strings.TrimSpace(r.Header.Get("X-Real-IP")); xri != "" {
			if parsed := net.ParseIP(xri); parsed != nil {
				return parsed.String()
			}
		}
	}
	return host
}

// DeviceAuthLimitKey builds the composite rate-limit key for a remote IP and device ID.
func DeviceAuthLimitKey(remoteIP, deviceID string) string {
	if remoteIP == "" {
		return deviceID
	}
	return remoteIP + "\x00" + deviceID
}

// AuthLimiter throttles per-device password guessing. Failures impose an
// exponentially growing cooldown (capped at AuthFailMaxDelay) during which new
// attempts are rejected without even comparing the password; a successful auth
// clears the state.
type AuthLimiter struct {
	mu     sync.Mutex
	states map[string]*authFailState
	now    func() time.Time // injectable for tests
}

type authFailState struct {
	failures int
	nextAt   time.Time
}

// NewAuthLimiter creates a new AuthLimiter using time.Now.
func NewAuthLimiter() *AuthLimiter {
	return &AuthLimiter{states: make(map[string]*authFailState), now: time.Now}
}

// SetClock overrides the time source (intended for tests).
func (l *AuthLimiter) SetClock(now func() time.Time) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if now == nil {
		l.now = time.Now
	} else {
		l.now = now
	}
}

// Wait returns the remaining cooldown before the next auth attempt for
// key is allowed; 0 means an attempt may proceed.
func (l *AuthLimiter) Wait(key string) time.Duration {
	if l == nil {
		return 0
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	st := l.states[key]
	if st == nil {
		return 0
	}
	now := l.now()
	if d := st.nextAt.Sub(now); d > 0 {
		return d
	}
	if now.Sub(st.nextAt) > AuthLimiterStaleTTL {
		delete(l.states, key)
	}
	return 0
}

// Fail records a failed auth attempt and returns the cooldown now in effect.
func (l *AuthLimiter) Fail(key string) time.Duration {
	if l == nil {
		return 0
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	now := l.now()
	st := l.states[key]
	if st == nil {
		if len(l.states) >= AuthLimiterMaxKeys {
			for k, v := range l.states {
				if now.After(v.nextAt) {
					delete(l.states, k)
				}
			}
		}
		if len(l.states) >= AuthLimiterMaxKeys {
			var oldestKey string
			var oldestTime time.Time
			for k, v := range l.states {
				if oldestKey == "" || v.nextAt.Before(oldestTime) {
					oldestKey, oldestTime = k, v.nextAt
				}
			}
			if oldestKey != "" {
				delete(l.states, oldestKey)
			}
		}
		st = &authFailState{}
		l.states[key] = st
	}
	st.failures++
	shift := st.failures - 1
	if shift > 5 { // 200ms << 5 already exceeds the cap; avoid int64 overflow
		shift = 5
	}
	delay := AuthFailBaseDelay << shift
	if delay > AuthFailMaxDelay {
		delay = AuthFailMaxDelay
	}
	st.nextAt = now.Add(delay)
	return delay
}

// Success clears the failure state for key after a successful auth.
func (l *AuthLimiter) Success(key string) {
	if l == nil {
		return
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	delete(l.states, key)
}

// EnrollLimiter bounds brand-new device identity creation per remote IP
// while allowing reconnecting registered devices without delay.
type EnrollLimiter struct {
	mu      sync.Mutex
	buckets map[string]*enrollBucket
	now     func() time.Time
}

type enrollBucket struct {
	tokens float64
	last   time.Time
}

// NewEnrollLimiter creates a new EnrollLimiter using time.Now.
func NewEnrollLimiter() *EnrollLimiter {
	return &EnrollLimiter{buckets: make(map[string]*enrollBucket), now: time.Now}
}

// SetClock overrides the time source (intended for tests).
func (l *EnrollLimiter) SetClock(now func() time.Time) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if now == nil {
		l.now = time.Now
	} else {
		l.now = now
	}
}

// Allow reports whether a new enrollment from ip is permitted under the token bucket.
func (l *EnrollLimiter) Allow(ip string) bool {
	if l == nil || ip == "" {
		return true
	}
	if parsed := net.ParseIP(ip); parsed != nil && parsed.IsLoopback() {
		return true
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	now := l.now()
	b := l.buckets[ip]
	if b == nil {
		if len(l.buckets) >= EnrollMaxBuckets {
			for k, v := range l.buckets {
				if now.Sub(v.last) > 10*time.Minute {
					delete(l.buckets, k)
				}
			}
		}
		if len(l.buckets) >= EnrollMaxBuckets {
			var oldestKey string
			var oldestTime time.Time
			for k, v := range l.buckets {
				if oldestKey == "" || v.last.Before(oldestTime) {
					oldestKey, oldestTime = k, v.last
				}
			}
			if oldestKey != "" {
				delete(l.buckets, oldestKey)
			}
		}
		b = &enrollBucket{tokens: EnrollBurstPerIP, last: now}
		l.buckets[ip] = b
	}
	elapsed := now.Sub(b.last).Seconds()
	if elapsed > 0 {
		b.tokens += elapsed * EnrollRefillPerSec
		if b.tokens > EnrollBurstPerIP {
			b.tokens = EnrollBurstPerIP
		}
		b.last = now
	}
	if b.tokens < 1.0 {
		return false
	}
	b.tokens -= 1.0
	return true
}
