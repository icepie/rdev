package client

import (
	"errors"
	"strings"
	"testing"

	"github.com/lxzan/gws"
)

func TestInstanceLockPreventsDuplicateClient(t *testing.T) {
	t.Setenv("RDEV_IDENTITY_DIR", t.TempDir())

	first := NewClient("wss://example.test", "device-1", "", "")
	second := NewClient("wss://example.test", "device-1", "", "")
	other := NewClient("wss://example.test", "device-2", "", "")

	if err := first.acquireInstanceLock(); err != nil {
		t.Fatalf("first lock failed: %v", err)
	}
	defer first.releaseInstanceLock()

	if err := second.Run(); err == nil || !strings.Contains(err.Error(), "already running") {
		t.Fatalf("expected duplicate Run() to fail with already running, got: %v", err)
	}

	if err := other.acquireInstanceLock(); err != nil {
		t.Fatalf("different client ID should not be blocked: %v", err)
	}
	other.releaseInstanceLock()

	first.releaseInstanceLock()
	if err := second.acquireInstanceLock(); err != nil {
		t.Fatalf("expected second client to acquire lock after release, got: %v", err)
	}
	second.releaseInstanceLock()
}

func TestOnCloseMarksConnectionReplaced(t *testing.T) {
	t.Setenv("RDEV_IDENTITY_DIR", t.TempDir())

	t.Run("connection replaced", func(t *testing.T) {
		c := NewClient("", "replaced-test", "", "")
		sock := &gws.Conn{}
		c.mu.Lock()
		c.conn = sock
		c.mu.Unlock()

		(&wsEventHandler{client: c}).OnClose(sock, errors.New("gws: connection closed, code=1000, reason=connection replaced"))
		if !c.isReplaced() {
			t.Fatal("expected client to be marked replaced")
		}
		select {
		case <-c.done:
		default:
			t.Fatal("expected disconnect notification")
		}
	})

	t.Run("normal close", func(t *testing.T) {
		c := NewClient("", "normal-close-test", "", "")
		sock := &gws.Conn{}
		c.mu.Lock()
		c.conn = sock
		c.mu.Unlock()

		(&wsEventHandler{client: c}).OnClose(sock, errors.New("gws: connection closed, code=1006, reason=unexpected EOF"))
		if c.isReplaced() {
			t.Fatal("did not expect normal close to mark client replaced")
		}
	})
}
