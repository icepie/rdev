//go:build windows && (amd64 || 386)

package ptyutil

import (
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"

	winpty "github.com/iamacarpet/go-winpty"
	"golang.org/x/sys/windows"
	"rdev/internal/wincompat"
)

type readCloser struct {
	io.Reader
	io.Closer
}

type winPTYProcess struct {
	mu       sync.RWMutex
	wp       *winpty.WinPTY
	waitProc windows.Handle // duplicated process handle owned by Wait()
	stdin    io.WriteCloser
	stdout   io.ReadCloser
	closed   int32 // atomic: 1 = closed
}

func startWinPTY(cfg *Config) (*Process, error) {
	dir := findWinPTYDir()
	if dir == "" {
		return nil, fmt.Errorf("winpty runtime not found")
	}

	shell := cfg.Shell
	if shell == "" {
		shell = detectShell()
	}
	cmdline := quoteWindowsArg(shell)
	if cfg.Command != "" {
		cmdline += " " + shellFlag() + " " + quoteWindowsArg(cfg.Command)
	}

	rows, cols := initialSize(cfg)
	wd, _ := os.Getwd()
	opts := winpty.Options{
		DLLPrefix:   dir,
		Command:     cmdline,
		Dir:         wd,
		Env:         append(os.Environ(), cfg.Env...),
		InitialCols: uint32(cols),
		InitialRows: uint32(rows),
	}
	wp, err := winpty.OpenWithOptions(opts)
	if err != nil {
		return nil, err
	}
	var waitProc windows.Handle
	if raw := windows.Handle(wp.GetProcHandle()); raw != 0 && raw != windows.InvalidHandle {
		cur := windows.CurrentProcess()
		if dupErr := windows.DuplicateHandle(cur, raw, cur, &waitProc, 0, false, windows.DUPLICATE_SAME_ACCESS); dupErr != nil {
			waitProc = 0
		}
	}
	stdout := &readCloser{Reader: wincompat.DecodeOutput(wp.StdOut), Closer: wp.StdOut}
	return &Process{legacy: &winPTYProcess{
		wp:       wp,
		waitProc: waitProc,
		stdin:    wincompat.NormalizeLineEndings(wp.StdIn),
		stdout:   stdout,
	}}, nil
}

func findWinPTYDir() string {
	candidates := []string{}
	if dir := os.Getenv("RDEV_WINPTY_DIR"); dir != "" {
		candidates = append(candidates, dir)
	}
	if exe, err := os.Executable(); err == nil {
		base := filepath.Dir(exe)
		candidates = append(candidates, filepath.Join(base, "winpty"), base)
	}
	if tmp := os.Getenv("TEMP"); tmp != "" {
		candidates = append(candidates, filepath.Join(tmp, "rdev-winpty"))
	}
	for _, dir := range candidates {
		if fileExists(filepath.Join(dir, "winpty.dll")) && fileExists(filepath.Join(dir, "winpty-agent.exe")) {
			return dir
		}
	}
	return ""
}

func fileExists(path string) bool {
	st, err := os.Stat(path)
	return err == nil && !st.IsDir()
}

func quoteWindowsArg(s string) string {
	if s == "" {
		return `""`
	}
	if !strings.ContainsAny(s, " \t\"\\") {
		return s
	}
	return `"` + strings.ReplaceAll(s, `"`, `\"`) + `"`
}

func (p *winPTYProcess) Read(b []byte) (int, error) {
	if atomic.LoadInt32(&p.closed) == 1 {
		return 0, io.EOF
	}
	return p.stdout.Read(b)
}
func (p *winPTYProcess) Write(b []byte) (int, error) {
	if atomic.LoadInt32(&p.closed) == 1 {
		return 0, fmt.Errorf("winpty: closed")
	}
	return p.stdin.Write(b)
}
func (p *winPTYProcess) Resize(rows, cols uint16) error {
	p.mu.RLock()
	defer p.mu.RUnlock()
	if atomic.LoadInt32(&p.closed) == 1 {
		return fmt.Errorf("winpty: closed")
	}
	p.wp.SetSize(uint32(cols), uint32(rows))
	return nil
}
func (p *winPTYProcess) Close() error {
	p.mu.Lock()
	defer p.mu.Unlock()
	if !atomic.CompareAndSwapInt32(&p.closed, 0, 1) {
		return nil
	}
	if h := windows.Handle(p.wp.GetProcHandle()); h != 0 && h != windows.InvalidHandle {
		_ = windows.TerminateProcess(h, 1)
	}
	p.wp.Close()
	return nil
}
func (p *winPTYProcess) Wait() (int, error) {
	if p.waitProc != 0 {
		h := p.waitProc
		defer windows.CloseHandle(h)
		_, err := windows.WaitForSingleObject(h, windows.INFINITE)
		if err != nil {
			return -1, err
		}
		var code uint32
		if err := windows.GetExitCodeProcess(h, &code); err != nil {
			return -1, err
		}
		return int(code), nil
	}
	p.mu.RLock()
	if atomic.LoadInt32(&p.closed) == 1 {
		p.mu.RUnlock()
		return -1, fmt.Errorf("winpty: closed")
	}
	h := syscall.Handle(p.wp.GetProcHandle())
	p.mu.RUnlock()
	_, err := windows.WaitForSingleObject(windows.Handle(h), windows.INFINITE)
	if err != nil {
		return -1, err
	}
	var code uint32
	if err := windows.GetExitCodeProcess(windows.Handle(h), &code); err != nil {
		return -1, err
	}
	return int(code), nil
}
