package agentutil

import (
	"context"
	"path"
	"strings"
	"sync"
)

// FileMutations serializes Agent read/modify/write transactions on the
// same device path, while unrelated files and devices remain independent.
// Waits are cancelable; idle keys are removed to bound the registry's lifetime.
type FileMutations struct {
	mu    sync.Mutex
	paths map[string]*fileMutation
}

type fileMutation struct {
	token chan struct{}
	refs  int
}

// MutationKey normalizes a (device, goos, file) tuple into a lock registry key.
func MutationKey(device, goos, file string) string {
	if goos == "windows" {
		file = strings.ToLower(strings.ReplaceAll(file, `\`, "/"))
	}
	return device + "\x00" + path.Clean(file)
}

// Acquire acquires an exclusive per-path mutation lock, respecting ctx cancellation.
func (m *FileMutations) Acquire(ctx context.Context, device, goos, file string) (func(), error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	key := MutationKey(device, goos, file)
	m.mu.Lock()
	if m.paths == nil {
		m.paths = make(map[string]*fileMutation)
	}
	entry := m.paths[key]
	if entry == nil {
		entry = &fileMutation{token: make(chan struct{}, 1)}
		m.paths[key] = entry
	}
	entry.refs++
	m.mu.Unlock()
	dropRef := func() {
		m.mu.Lock()
		entry.refs--
		if entry.refs == 0 {
			delete(m.paths, key)
		}
		m.mu.Unlock()
	}
	select {
	case entry.token <- struct{}{}:
		var once sync.Once
		release := func() { once.Do(func() { <-entry.token; dropRef() }) }
		if err := ctx.Err(); err != nil {
			release()
			return nil, err
		}
		return release, nil
	case <-ctx.Done():
		dropRef()
		return nil, ctx.Err()
	}
}
