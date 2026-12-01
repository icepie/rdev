//go:build windows

package telemetry

import (
	"context"
	"net"
	"strconv"
	"syscall"

	"rdev/internal/protocol"

	psnet "github.com/shirou/gopsutil/v4/net"
)

func collectProcessConnections(ctx context.Context, pid int32) ([]int, []protocol.HostProcessConnection, int) {
	stats, err := psnet.ConnectionsPidWithContext(ctx, "all", pid)
	if err != nil || len(stats) == 0 {
		return nil, nil, 0
	}
	portSet := make(map[int]struct{})
	conns := make([]protocol.HostProcessConnection, 0, len(stats))
	for _, s := range stats {
		isV6 := s.Family == syscall.AF_INET6
		var proto string
		switch s.Type {
		case syscall.SOCK_STREAM:
			if isV6 {
				proto = "tcp6"
			} else {
				proto = "tcp"
			}
		case syscall.SOCK_DGRAM:
			if isV6 {
				proto = "udp6"
			} else {
				proto = "udp"
			}
		default:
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
		if (s.Status == "LISTEN" || ((proto == "udp" || proto == "udp6") && s.Raddr.Port == 0)) && s.Laddr.Port > 0 {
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

func collectProcessAwakeReasons(_ context.Context, _ int32) []string {
	return nil
}
