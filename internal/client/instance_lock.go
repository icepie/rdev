package client

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"

	"github.com/gofrs/flock"
)

func instanceLockPath(identityPath string) string {
	if strings.HasSuffix(identityPath, ".json") {
		return strings.TrimSuffix(identityPath, ".json") + ".lock"
	}
	return identityPath + ".lock"
}

// acquireInstanceLock takes a non-blocking exclusive file lock for the client's
// identity file so two local processes cannot fight over the same identity.
func (c *Client) acquireInstanceLock() error {
	if c.identityPath == "" {
		return nil
	}
	lockPath := instanceLockPath(c.identityPath)
	if err := os.MkdirAll(filepath.Dir(lockPath), 0700); err != nil {
		return fmt.Errorf("create client lock directory: %w", err)
	}
	lock := flock.New(lockPath)
	locked, err := lock.TryLock()
	if err != nil {
		return fmt.Errorf("acquire client instance lock %s: %w", lockPath, err)
	}
	if !locked {
		id := c.requestedID
		if id == "" {
			id = c.clientID
		}
		return fmt.Errorf("another rdev client instance is already running for %q (%s)", id, lockPath)
	}
	c.lockMu.Lock()
	c.instanceLock = lock
	c.lockMu.Unlock()
	return nil
}

func (c *Client) releaseInstanceLock() {
	c.lockMu.Lock()
	lock := c.instanceLock
	c.instanceLock = nil
	c.lockMu.Unlock()
	if lock != nil {
		_ = lock.Unlock()
	}
}
