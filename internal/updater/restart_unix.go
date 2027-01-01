//go:build !windows

package updater

import (
	"os"
	"syscall"
)

func restartSelf() error {
	exe, err := resolveSelfExecutable()
	if err != nil {
		return err
	}
	return syscall.Exec(exe, os.Args, os.Environ())
}

func restartWithArgs(exePath string, args []string) error {
	exe := exePath
	if exe == "" {
		var err error
		exe, err = resolveSelfExecutable()
		if err != nil {
			return err
		}
	}
	argv := make([]string, 0, len(args)+1)
	argv = append(argv, exe)
	argv = append(argv, args...)
	return syscall.Exec(exe, argv, os.Environ())
}
