package server

import (
	"net"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"time"
)

// originOK guards WebSocket upgrades against cross-site WebSocket hijacking
// (browsers send Origin but do not enforce CORS on WS upgrades). Non-browser
// clients (CLI, curl) send no Origin header and are allowed; when Origin is
// present its host must match the request Host exactly.
func originOK(r *http.Request) bool {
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

// requireOrigin rejects WebSocket upgrade requests with a foreign Origin.
func requireOrigin(w http.ResponseWriter, r *http.Request) bool {
	if originOK(r) {
		return true
	}
	http.Error(w, "forbidden origin", http.StatusForbidden)
	return false
}

// authRateLimiter throttles per-device password guessing. Failures impose an
// exponentially growing cooldown (capped at authFailMaxDelay) during which new
// attempts are rejected without even comparing the password; a successful auth
// clears the state.
type authRateLimiter struct {
	mu     sync.Mutex
	states map[string]*authFailState
	now    func() time.Time // injectable for tests
}

type authFailState struct {
	failures int
	nextAt   time.Time
}

const (
	authFailBaseDelay   = 200 * time.Millisecond
	authFailMaxDelay    = 5 * time.Second
	authLimiterMaxKeys  = 4096
	authLimiterStaleTTL = 15 * time.Minute
)

func newAuthRateLimiter() *authRateLimiter {
	return &authRateLimiter{states: make(map[string]*authFailState), now: time.Now}
}

func remoteAddrIP(addr net.Addr) string {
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

func requestClientIP(r *http.Request) string {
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

func deviceAuthLimitKey(remoteIP, deviceID string) string {
	if remoteIP == "" {
		return deviceID
	}
	return remoteIP + "\x00" + deviceID
}

// wait returns the remaining cooldown before the next auth attempt for
// key is allowed; 0 means an attempt may proceed.
func (l *authRateLimiter) wait(key string) time.Duration {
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
	if now.Sub(st.nextAt) > authLimiterStaleTTL {
		delete(l.states, key)
	}
	return 0
}

// fail records a failed auth attempt and returns the cooldown now in effect.
func (l *authRateLimiter) fail(key string) time.Duration {
	if l == nil {
		return 0
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	now := l.now()
	st := l.states[key]
	if st == nil {
		if len(l.states) >= authLimiterMaxKeys {
			for k, v := range l.states {
				if now.After(v.nextAt) {
					delete(l.states, k)
				}
			}
		}
		if len(l.states) >= authLimiterMaxKeys {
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
	delay := authFailBaseDelay << shift
	if delay > authFailMaxDelay {
		delay = authFailMaxDelay
	}
	st.nextAt = now.Add(delay)
	return delay
}

// success clears the failure state for key after a successful auth.
func (l *authRateLimiter) success(key string) {
	if l == nil {
		return
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	delete(l.states, key)
}

// enrollRateLimiter bounds brand-new device identity creation per remote IP
// while allowing reconnecting registered devices without delay.
type enrollRateLimiter struct {
	mu      sync.Mutex
	buckets map[string]*enrollBucket
	now     func() time.Time
}

type enrollBucket struct {
	tokens float64
	last   time.Time
}

const (
	enrollBurstPerIP   = 20.0
	enrollRefillPerSec = 1.0 / 3.0 // 20 new identities/min sustained
	enrollMaxBuckets   = 4096
)

func newEnrollRateLimiter() *enrollRateLimiter {
	return &enrollRateLimiter{buckets: make(map[string]*enrollBucket), now: time.Now}
}

func (l *enrollRateLimiter) allow(ip string) bool {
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
		if len(l.buckets) >= enrollMaxBuckets {
			for k, v := range l.buckets {
				if now.Sub(v.last) > 10*time.Minute {
					delete(l.buckets, k)
				}
			}
		}
		if len(l.buckets) >= enrollMaxBuckets {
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
		b = &enrollBucket{tokens: enrollBurstPerIP, last: now}
		l.buckets[ip] = b
	}
	elapsed := now.Sub(b.last).Seconds()
	if elapsed > 0 {
		b.tokens += elapsed * enrollRefillPerSec
		if b.tokens > enrollBurstPerIP {
			b.tokens = enrollBurstPerIP
		}
		b.last = now
	}
	if b.tokens < 1.0 {
		return false
	}
	b.tokens -= 1.0
	return true
}
