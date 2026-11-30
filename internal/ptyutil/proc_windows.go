//go:build windows

package ptyutil

import "github.com/aymanbagabas/go-pty"

func closeChildPTYSlave(_ pty.Pty) {}

func killPTYProcess(cmd *pty.Cmd) {
	if cmd == nil || cmd.Process == nil {
		return
	}
	_ = cmd.Process.Kill()
}
