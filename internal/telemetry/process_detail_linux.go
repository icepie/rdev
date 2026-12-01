//go:build linux

package telemetry

import (
	"context"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"rdev/internal/protocol"
)

func collectProcessConnections(ctx context.Context, pid int32) ([]int, []protocol.HostProcessConnection, int) {
	fdDir := fmt.Sprintf("/proc/%d/fd", pid)
	entries, err := os.ReadDir(fdDir)
	if err != nil {
		return nil, nil, 0
	}
	fdCount := len(entries)
	inodes := make(map[uint64]struct{})
	for _, entry := range entries {
		if ctx.Err() != nil {
			break
		}
		link, err := os.Readlink(filepath.Join(fdDir, entry.Name()))
		if err != nil {
			continue
		}
		if strings.HasPrefix(link, "socket:[") && strings.HasSuffix(link, "]") {
			raw := link[len("socket:[") : len(link)-1]
			if inode, err := strconv.ParseUint(raw, 10, 64); err == nil && inode > 0 {
				inodes[inode] = struct{}{}
			}
		}
	}
	if len(inodes) == 0 {
		return nil, nil, fdCount
	}

	var conns []protocol.HostProcessConnection
	portSet := make(map[int]struct{})
	for _, proto := range []string{"tcp", "tcp6", "udp", "udp6"} {
		if ctx.Err() != nil {
			break
		}
		raw, err := os.ReadFile("/proc/net/" + proto)
		if err != nil {
			continue
		}
		c, ports := parseProcNetTable(proto, string(raw), inodes)
		conns = append(conns, c...)
		for _, p := range ports {
			portSet[p] = struct{}{}
		}
	}
	sortConnections(conns)
	return sortedIntSet(portSet), conns, fdCount
}

func collectProcessAwakeReasons(_ context.Context, pid int32) []string {
	entries, err := os.ReadDir("/run/systemd/inhibit")
	if err != nil {
		return nil
	}
	var reasons []string
	for _, e := range entries {
		if e.IsDir() || strings.HasSuffix(e.Name(), ".ref") {
			continue
		}
		raw, err := os.ReadFile(filepath.Join("/run/systemd/inhibit", e.Name()))
		if err != nil {
			continue
		}
		if reason := parseSystemdInhibitor(string(raw), pid); reason != "" {
			reasons = append(reasons, reason)
		}
	}
	return reasons
}
