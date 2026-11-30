//go:build !windows

package ptyutil

import (
	"syscall"

	"github.com/aymanbagabas/go-pty"
)

// closeChildPTYSlave closes the parent's copy of the Unix PTY slave FD once
// the child process has inherited it, so Read returns EOF immediately on child
// exit instead of blocking until a timeout forces Close.
func closeChildPTYSlave(pseudo pty.Pty) {
	if up, ok := pseudo.(pty.UnixPty); ok {
		if slave := up.Slave(); slave != nil {
			_ = slave.Close()
		}
	}
}

// killPTYProcess terminates the PTY child's process group (and process as a
// fallback) so closing a session does not leave orphan background children
// holding the slave FD open.
func killPTYProcess(cmd *pty.Cmd) {
	if cmd == nil || cmd.Process == nil {
		return
	}
	pid := cmd.Process.Pid
	if pid > 0 {
		_ = syscall.Kill(-pid, syscall.SIGKILL)
	}
	_ = cmd.Process.Kill()
}
