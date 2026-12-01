//go:build darwin

package telemetry

import (
	"context"
	"fmt"
	"net"
	"os/exec"
	"strconv"
	"syscall"
	"time"

	"rdev/internal/protocol"

	psnet "github.com/shirou/gopsutil/v4/net"
)

func collectProcessConnections(ctx context.Context, pid int32) ([]int, []protocol.HostProcessConnection, int) {
	if stats, err := psnet.ConnectionsPidWithContext(ctx, "all", pid); err == nil && len(stats) > 0 {
		portSet := make(map[int]struct{})
		conns := make([]protocol.HostProcessConnection, 0, len(stats))
		for _, s := range stats {
			proto := gopsutilConnProto(s.Family, s.Type)
			if proto == "" {
				continue
			}
			localAddr := ""
			if s.Laddr.Port > 0 || s.Laddr.IP != "" {
				localAddr = net.JoinHostPort(s.Laddr.IP, strconv.Itoa(int(s.Laddr.Port)))
			}
			remoteAddr := ""
			if s.Raddr.Port > 0 {
				remoteAddr = net.JoinHostPort(s.Raddr.IP, strconv.Itoa(int(s.Raddr.Port)))
			}
			if (s.Status == "LISTEN" || (proto == "udp" || proto == "udp6") && s.Raddr.Port == 0) && s.Laddr.Port > 0 {
				portSet[int(s.Laddr.Port)] = struct{}{}
			}
			conns = append(conns, protocol.HostProcessConnection{
				Proto:      proto,
				LocalAddr:  localAddr,
				RemoteAddr: remoteAddr,
				State:      s.Status,
			})
		}
		sortConnections(conns)
		return sortedIntSet(portSet), conns, 0
	}

	// Bounded fallback via lsof for this single inspected PID.
	cmdCtx, cancel := context.WithTimeout(ctx, 1500*time.Millisecond)
	defer cancel()
	out, err := exec.CommandContext(cmdCtx, "lsof", "-nP", "-a", "-p", fmt.Sprintf("%d", pid), "-i").Output()
	if err != nil || len(out) == 0 {
		return nil, nil, 0
	}
	conns, ports := parseLsofConnections(string(out))
	sortConnections(conns)
	return ports, conns, 0
}

func gopsutilConnProto(family, sockType uint32) string {
	isV6 := family == syscall.AF_INET6
	switch sockType {
	case syscall.SOCK_STREAM:
		if isV6 {
			return "tcp6"
		}
		return "tcp"
	case syscall.SOCK_DGRAM:
		if isV6 {
			return "udp6"
		}
		return "udp"
	default:
		return ""
	}
}

func collectProcessAwakeReasons(ctx context.Context, pid int32) []string {
	cmdCtx, cancel := context.WithTimeout(ctx, 1500*time.Millisecond)
	defer cancel()
	out, err := exec.CommandContext(cmdCtx, "pmset", "-g", "assertions").Output()
	if err != nil || len(out) == 0 {
		return nil
	}
	return parsePmsetAssertions(string(out), pid)
}
