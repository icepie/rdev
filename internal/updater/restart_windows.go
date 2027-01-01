//go:build windows

package updater

import (
	"os"
	"os/exec"
	"strconv"
)

func restartSelf() error {
	return restartWithArgs("", os.Args[1:])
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
	cmd := exec.Command(exe, args...)
	cmd.Stdout = os.Stdout
	cmd.Stderr = os.Stderr
	cmd.Stdin = os.Stdin
	cmd.Env = append(os.Environ(), "RDEV_UPDATE_PARENT_PID="+strconv.Itoa(os.Getpid()))
	if err := cmd.Start(); err != nil {
		return err
	}
	os.Exit(0)
	return nil
}
